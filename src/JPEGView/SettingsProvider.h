#pragma once

#include "Helpers.h"
#include "FileList.h"
#include "UserCommand.h"
#include "ProcessParams.h"
#include "HashCompareLPCTSTR.h"
#include <hash_map>


typedef stdext::hash_map<LPCTSTR, LPCTSTR, CHashCompareLPCTSTR> IniHashMap;

// INI settings
// All settings are first searched in a file name JPEGView.ini located in User/AppData/Roaming/JPEGView
// If not found there, the setting is searched in JPEGView.ini located in the EXE path of the application
class CSettingsProvider
{
public:
	// Singleton instance
	static CSettingsProvider& This();

	// The methods correspond to the INI file settings
	bool StoreToEXEPath() { return m_bStoreToEXEPath; }
	// 快捷键 for OCR，默认 "Ctrl+Q"，可在 INI 中用 OcrShortcut 覆盖（KeyMap.txt 的映射会被它替换）
	LPCTSTR OcrShortcut() { return m_sOcrShortcut; }
	// OCR 语言优先级列表（逗号分隔的 BCP-47 标签）。留空 = 用系统已装的 OCR 语言。
	LPCTSTR OcrLanguages() { return m_sOcrLanguages; }
	double Contrast() { return m_dContrast; }
	double Gamma() { return m_dGamma; }
	double Saturation() { return m_dSaturation; }
	double Sharpen() { return m_dSharpen; }
	double CyanRed() { return m_dCyanRed; }
	double MagentaGreen() { return m_dMagentaGreen; }
	double YellowBlue() { return m_dYellowBlue; }
	bool HighQualityResampling() { return m_bHQRS; }
	bool DefaultSelectionMode() { return m_bDefaultSelectionMode; }
	bool ShowFileName() { return m_bShowFileName; }
	bool ShowFileInfo() { return m_bShowFileInfo; }
	bool ShowEXIFDateInTitle() { return m_bShowEXIFDateInTitle; }
	bool ShowFullPathInTitle() { return m_bShowFullPathInTitle; }
	bool ShowHistogram() { return m_bShowHistogram; }
	bool ShowJPEGComments() { return m_bShowJPEGComments; }
	bool ShowNavPanel() { return m_bShowNavPanel; }
	bool ShowBottomPanel() { return m_bShowBottomPanel; }
	bool ShowZoomNavigator() { return m_bShowZoomNavigator; }
	bool ShowFullScreen() { return m_bShowFullScreen; }
	bool AutoFullScreen() { return m_bAutoFullScreen; }
	float BlendFactorNavPanel() { return m_fBlendFactorNavPanel; }
	float ScaleFactorNavPanel() { return m_fScaleFactorNavPanel; }
	bool KeepParams() { return m_bKeepParams; }
	LPCTSTR Language() { return m_sLanguage; }
	Helpers::CPUType AlgorithmImplementation() { return m_eCPUAlgorithm; }
	int NumberOfCoresToUse() { return m_nNumCores; }
	// P2-5: effective pixel cap (MaxImagePixelsMP INI setting, megapixels).
	// Default 256 MP; the byte cap in MaxImageDef.h still applies on top.
	size_t MaxImagePixels() { return m_nMaxImagePixels; }
	EFilterType DownsamplingFilter() { return m_eDownsamplingFilter; }
	Helpers::ESorting Sorting() { return m_eSorting; }
	bool IsSortedAscending() { return m_bIsSortedAscending; }
	Helpers::ENavigationMode Navigation() { return m_eNavigation; }
	bool NavigateWithMouseWheel() { return m_bNavigateMouseWheel; }
	double MouseWheelZoomSpeed() { return m_dMouseWheelZoomSpeed; }
	Helpers::EAutoZoomMode AutoZoomMode() { return m_eAutoZoomMode; }
	Helpers::EAutoZoomMode AutoZoomModeFullscreen() { return m_eAutoZoomModeFullscreen; }
	int DisplayMonitor() { return m_nDisplayMonitor; }
	void SetMonitorOverride(int nMonitor) { m_nDisplayMonitor = nMonitor; }
	bool AutoContrastCorrection() { return m_bAutoContrastCorrection; }
	double AutoContrastAmount() { return m_dAutoContrastAmount; }
	float* ColorCorrectionAmounts(); // can't be declared inline due to compiler bug...sad but true
	double AutoBrightnessAmount() { return m_dAutoBrightnessAmount; }
	bool LocalDensityCorrection() { return m_bLocalDensityCorrection; }
	double BrightenShadows() { return m_dBrightenShadows; }
	double DarkenHighlights() { return m_dDarkenHighlights; }
	double BrightenShadowsSteepness() { return m_dBrightenShadowsSteepness; }
	CImageProcessingParams LandscapeModeParams(const CImageProcessingParams& templParams);
	bool LandscapeMode() { return m_bLandscapeMode; }
	int MaxSlideShowFileListSize() { return m_nMaxSlideShowFileListSize; }
	Helpers::ETransitionEffect SlideShowTransitionEffect() { return m_eSlideShowTransitionEffect; }
	int SlideShowEffectTimeMs() { return m_nSlideShowEffectTimeMs; }
	bool ForceGDIPlus() { return m_bForceGDIPlus; }
	bool SingleInstance() { return m_bSingleInstance; }
	bool SingleFullScreenInstance() { return m_bSingleFullScreenInstance; }
	int JPEGSaveQuality() { return m_nJPEGSaveQuality; }
	// F-H09: chroma subsampling for JPEG saves, as 444/422/420 (see the
	// JPEGSaveSubsampling INI key). Anything else maps to 420.
	int JPEGSaveSubsampling() { return m_nJPEGSaveSubsampling; }
	int WEBPSaveQuality() { return m_nWEBPSaveQuality; }
	int JXLSaveQuality() { return m_nJXLSaveQuality; }
	// A1: compression ratio for lossy JP2 saves (1 = best quality, 100 = smallest).
	int JP2LossyRate() { return m_nJP2LossyRate; }
	LPCTSTR DefaultSaveFormat() { return m_sDefaultSaveFormat; }
	LPCTSTR FilesProcessedByWIC() { return m_sFilesProcessedByWIC; }
	LPCTSTR FileEndingsRAW() { return m_sFileEndingsRAW; }
	LPCTSTR FileEndingsExtra() { return m_sFileEndingsExtra; }
	void AddTemporaryRAWFileEnding(LPCTSTR sEnding) { m_sFileEndingsRAW += CString(_T(";*.")) + sEnding; }
	int DisplayFullSizeRAW() { return m_nDisplayFullSizeRAW; }
	// GainMapDefault: default view for gain-map (HDR) images, 0 = SDR, 1 = HDR.
	int GainMapDefault() { return m_nGainMapDefault; }
	bool CreateParamDBEntryOnSave() { return m_bCreateParamDBEntryOnSave; }
	bool SaveWithoutPrompt() { return m_bSaveWithoutPrompt; }
	bool CropWithoutPromptLosslessJPEG() { return m_bCropWithoutPromptLosslessJPEG; }
	Helpers::EDeleteConfirmation DeleteConfirmation() { return m_eDeleteConfirmation; }
	bool AllowFileDeletion() { return m_bAllowFileDeletion; }
	bool WrapAroundFolder() { return m_bWrapAroundFolder && m_eNavigation == Helpers::NM_LoopDirectory; }
	bool ExchangeXButtons() { return m_bExchangeXButtons; }
	bool AutoRotateEXIF() { return m_bAutoRotateEXIF; }
	bool UseEmbeddedColorProfiles() { return m_bUseEmbeddedColorProfiles; }
	LPCTSTR ACCExclude() { return m_sACCExclude; }
	LPCTSTR ACCInclude() { return m_sACCInclude; }
	LPCTSTR LDCExclude() { return m_sLDCExclude; }
	LPCTSTR LDCInclude() { return m_sLDCInclude; }
	LPCTSTR CopyRenamePattern() { return m_sCopyRenamePattern; }
	CRect DefaultWindowRect() { return m_defaultWindowRect; }
	CRect StickyWindowRect() { return m_stickyWindowRect; }
	bool StickyWindowSize() { return m_bStickyWindowSize; }
	bool DefaultWndToImage() { return m_bDefaultWndToImage; }
	bool DefaultMaximized() { return m_bDefaultMaximized; }
	bool ExplicitWindowRect() { return m_bExplicitWindowRect; }
	CSize DefaultFixedCropSize() { return m_DefaultFixedCropSize; }
	COLORREF ColorBackground() { return m_colorBackground; }
	COLORREF ColorGUI() { return m_colorGUI; }
	COLORREF ColorHighlight() { return m_colorHighlight; }
	COLORREF ColorSelected() { return m_colorSelected; }
	COLORREF ColorSlider() { return m_colorSlider; }
	COLORREF ColorFileName() { return m_colorFileName; }
	COLORREF ColorTransparency() { return m_colorTransparency; }
	LPCTSTR DefaultGUIFont() { return m_defaultGUIFont; }
	LPCTSTR FileNameFont() { return m_fileNameFont; }
	const CUnsharpMaskParams& UnsharpMaskParams() { return m_unsharpMaskParms; }
	bool RTShowGridLines() { return m_bRTShowGridLines; }
	bool RTAutoCrop() { return m_bRTAutoCrop; }
	bool RTPreserveAspectRatio() { return m_bRTPreserveAspectRatio; }
	LPCTSTR FileNameFormat() { return m_sFileNameFormat; }
	bool ReloadWhenDisplayedImageChanged() { return m_bReloadWhenDisplayedImageChanged; }
	bool AllowEditGlobalSettings() { return m_bAllowEditGlobalSettings; }
	double PrintMargin() { return m_dPrintMargin; }
	double DefaultPrintWidth() { return m_dDefaultPrintWidth; }
	Helpers::EMeasureUnits MeasureUnit() { return m_eMeasureUnit; }
	CSize MinimalWindowSize() { return m_minimalWindowSize; }
	int MinimalDisplayTime() { return m_minimalDisplayTime; }
	CSize UserCropAspectRatio() { return m_userCropAspectRatio; }
	LPCTSTR WallpaperPath() { return m_sWallpaperPath; }
	bool SkipFileOpenDialogOnStartup() { return m_bSkipFileOpenDialogOnStartup; }
	Helpers::EIniEditor IniEditor() { return m_eIniEditor; }
	LPCTSTR CustomIniEditor() { return m_sIniEditor; }
	LPCTSTR GPSMapProvider() { return m_sGPSMapProvider; }
	bool FlashWindowAlert() { return m_bFlashWindowAlert; }
	bool BeepSoundAlert() { return m_bBeepSoundAlert; }
	bool WindowBorderlessOnStartup() { return m_bWindowBorderlessOnStartup; }
	bool WindowAlwaysOnTopOnStartup() { return m_bWindowAlwaysOnTopOnStartup; }

	double ZoomPauseFactor() { return m_zoomPauseFactor; }  // while internally this is represented in doubles, using a whole number percent simplifies it for the user... configuring doubles is not user friendly at all

	// Returns if a user INI file exists
	bool ExistsUserINI();
	// F-H07: whether the most recent MakeSureUserINIExists() call failed
	// to ensure the user INI file (AppData directory creation or template
	// copy failed). Set by MakeSureUserINIExists() on every call; each
	// write-back caller reads it right after its call to tell a template
	// failure (defaults missing) apart from a write failure (settings lost).
	// A single bool return cannot carry that distinction, and folding the
	// ensure failure into the write-back bools would be wrong for
	// Add/Delete/Change: a template-only failure must not suppress the
	// listbox update for an add/change/delete that succeeded on disk.
	bool UserINITemplateFailed() const { return m_bUserINITemplateFailed; }
	// Copies the user INI file (in AppData/Roaming) from the INI file template JPEGView.ini.tpl
	// F-H07: returns false when the copy failed (true when there is no
	// user INI file to copy in EXE mode), so the caller can report it
	// instead of opening an editor on a nonexistent path.
	bool CopyUserINIFromTemplate();

	std::list<CUserCommand*> & UserCommandList() { return m_userCommands; }
	std::list<CUserCommand*> & OpenWithCommandList() { return m_openWithCommands; }

	// This will only save a subset of settings to the INI file located in AppData\JPEGView\JPEGView.ini.
	// Note that this INI file has precedence over the INI file at the program directory
	// F-H07: returns false when any of the INI writes failed, so the
	// caller can tell the user instead of silently losing the settings.
	bool SaveSettings(const CImageProcessingParams& procParams,
		EProcessingFlags eProcFlags,
		Helpers::ENavigationMode eNavigationMode, Helpers::ESorting eFileSorting, bool isSortedAscending,
		Helpers::EAutoZoomMode eAutoZoomMode, Helpers::EAutoZoomMode eAutoZoomModeFullScreen,
		bool bShowNavPanel, bool bShowFileName, bool bShowFileInfo,
		Helpers::ETransitionEffect eSlideShowTransitionEffect);

	// Saves the pattern used in the copy/rename dialog to rename files
	// F-H07: returns false when the INI write failed.
	bool SaveCopyRenamePattern(const CString& sPattern);

	// Saves the sticky window size to the INI file
	// F-H07: returns false when the INI write failed (true when the rect
	// is unchanged or empty and nothing was written).
	bool SaveStickyWindowRect(CRect rect);
	
	// Update user settings with settings from INI file template
	void UpdateUserSettings();

	// Deletes the open with command, returns index of the deleted command, -1 if invalid
	// or if the INI write failed (in which case the command is kept, not deleted)
	int DeleteOpenWithCommand(CUserCommand* pCommand);

	// Adds a new open with command
	// F-H07: returns false when the INI write failed (in which case the
	// in-memory insert is rolled back and the index is not consumed).
	bool AddOpenWithCommand(const CString& sCommandString);

	// Replaces the existing open with command by a new command
	// F-H07: returns false when the INI write failed (in which case the
	// in-memory swap is rolled back). F-L55: ensures the user INI exists first.
	bool ChangeOpenWithCommand(CUserCommand* pCommand, const CString& sCommandString);

	// Returns the next index for an open with entry
	int GetNextOpenWithIndex() { return m_nNextOpenWithIndex; }

	// Gets the path where the global INI file and the EXE is located
	LPCTSTR GetEXEPath() { return m_sEXEPath; }

	// Get the file name with path of the global INI file (in EXE path)
	LPCTSTR GetGlobalINIFileName() { return m_sIniNameGlobal; }
	// Get the file name with path of the user INI file (in AppData path)
	LPCTSTR GetUserINIFileName() { return m_sIniNameUser; }
	// Get the file name (without path) of the user INI file
	LPCTSTR GetINIFileTitle() { return m_sIniFileTitle; }

private:
	static CSettingsProvider* sm_instance;
	CString m_sEXEPath;
	CString m_sIniNameGlobal;
	CString m_sIniNameUser;
	CString m_sIniFileTitle;
	bool m_bUserINIExists;
	bool m_bUserINITemplateFailed;
	bool m_bStoreToEXEPath;
	CString m_sOcrShortcut;
	CString m_sOcrLanguages;
	int m_nNextOpenWithIndex;

	double m_dContrast;
	double m_dGamma;
	double m_dSaturation;
	double m_dSharpen;
	double m_dCyanRed;
	double m_dMagentaGreen;
	double m_dYellowBlue;
	bool m_bHQRS;
	bool m_bDefaultSelectionMode;
	bool m_bShowFileName;
	bool m_bShowFileInfo;
	bool m_bShowEXIFDateInTitle;
	bool m_bShowFullPathInTitle;
	bool m_bShowHistogram;
	bool m_bShowJPEGComments;
	bool m_bShowNavPanel;
	bool m_bShowBottomPanel;
	bool m_bShowZoomNavigator;
	bool m_bShowFullScreen;
	bool m_bAutoFullScreen;
	float m_fBlendFactorNavPanel;
	float m_fScaleFactorNavPanel;
	bool m_bKeepParams;
	CString m_sLanguage;
	Helpers::CPUType m_eCPUAlgorithm;
	int m_nNumCores;
	size_t m_nMaxImagePixels; // P2-5: effective pixel cap, from MaxImagePixelsMP
	EFilterType m_eDownsamplingFilter;
	Helpers::ESorting m_eSorting;
	bool m_bIsSortedAscending;
	Helpers::ENavigationMode m_eNavigation;
	bool m_bNavigateMouseWheel;
	double m_dMouseWheelZoomSpeed;
	Helpers::EAutoZoomMode m_eAutoZoomMode;
	Helpers::EAutoZoomMode m_eAutoZoomModeFullscreen;
	int m_nDisplayMonitor;
	bool m_bAutoContrastCorrection;
	double m_dAutoContrastAmount;
	float m_fColorCorrections[6];
	double m_dAutoBrightnessAmount;
	bool m_bLocalDensityCorrection;
	double m_dBrightenShadows;
	double m_dDarkenHighlights;
	double m_dBrightenShadowsSteepness;
	CString m_sLandscapeModeParams;
	bool m_bLandscapeMode;
	int m_nMaxSlideShowFileListSize;
	Helpers::ETransitionEffect m_eSlideShowTransitionEffect;
	int m_nSlideShowEffectTimeMs;
	bool m_bForceGDIPlus;
	bool m_bSingleInstance;
	bool m_bSingleFullScreenInstance;
	int m_nJPEGSaveQuality;
	int m_nJPEGSaveSubsampling; // F-H09: 444/422/420, default 420
	int m_nWEBPSaveQuality;
	int m_nJXLSaveQuality;
	int m_nJP2LossyRate;
	CString m_sDefaultSaveFormat;
	CString m_sFilesProcessedByWIC;
	CString m_sFileEndingsRAW;
	CString m_sFileEndingsExtra;
	int m_nDisplayFullSizeRAW;
	int m_nGainMapDefault;
	bool m_bCreateParamDBEntryOnSave;
	bool m_bWrapAroundFolder;
	bool m_bSaveWithoutPrompt;
	Helpers::EDeleteConfirmation m_eDeleteConfirmation;
	bool m_bAllowFileDeletion;
	bool m_bCropWithoutPromptLosslessJPEG;
	bool m_bExchangeXButtons;
	bool m_bAutoRotateEXIF;
	bool m_bUseEmbeddedColorProfiles;
	CString m_sACCExclude;
	CString m_sACCInclude;
	CString m_sLDCExclude;
	CString m_sLDCInclude;
	CString m_sCopyRenamePattern;
	CRect m_defaultWindowRect;
	CRect m_stickyWindowRect;
	bool m_bDefaultMaximized;
	bool m_bDefaultWndToImage;
	bool m_bStickyWindowSize;
	bool m_bExplicitWindowRect;
	CSize m_DefaultFixedCropSize;
	COLORREF m_colorBackground;
	COLORREF m_colorGUI;
	COLORREF m_colorHighlight;
	COLORREF m_colorSelected;
	COLORREF m_colorSlider;
	COLORREF m_colorFileName;
	COLORREF m_colorTransparency;
	CString m_defaultGUIFont;
	CString m_fileNameFont;
	CUnsharpMaskParams m_unsharpMaskParms;
	bool m_bRTShowGridLines;
	bool m_bRTAutoCrop;
	bool m_bRTPreserveAspectRatio;
	CString m_sFileNameFormat;
	bool m_bReloadWhenDisplayedImageChanged;
	bool m_bAllowEditGlobalSettings;
	double m_dPrintMargin;
	double m_dDefaultPrintWidth;
	Helpers::EMeasureUnits m_eMeasureUnit;
	CSize m_minimalWindowSize;
	int m_minimalDisplayTime;
	CSize m_userCropAspectRatio;
	CString m_sWallpaperPath;
	bool m_bSkipFileOpenDialogOnStartup;
	Helpers::EIniEditor  m_eIniEditor;
	CString m_sIniEditor;
	CString m_sGPSMapProvider;
	bool m_bFlashWindowAlert;
	bool m_bBeepSoundAlert;
	double m_zoomPauseFactor; // F-M33: was int, so 150% truncated to 1 and 50% to 0
	bool m_bWindowBorderlessOnStartup;
	bool m_bWindowAlwaysOnTopOnStartup;

	std::list<CUserCommand*> m_userCommands;
	std::list<CUserCommand*> m_openWithCommands;

	TCHAR* m_pIniGlobalSectionBuffer;
	TCHAR* m_pIniUserSectionBuffer;
	IniHashMap* m_pGlobalKeys;
	IniHashMap* m_pUserKeys;

	CString GetINITemplateName();
	// F-H07: returns false when the user INI file could not be ensured
	// (AppData directory creation or template copy failed); also records
	// the outcome in m_bUserINITemplateFailed for the caller.
	bool MakeSureUserINIExists();
	CString ReplacePlaceholdersFileNameFormat(const CString& sFileNameFormat);
	void ReadWriteableINISettings();

	LPCTSTR ReadUserIniString(LPCTSTR key);
	LPCTSTR ReadGlobalIniString(LPCTSTR key);
	LPCTSTR ReadIniString(LPCTSTR key, LPCTSTR fileName, IniHashMap*& keyMap, TCHAR*& pBuffer);
	void ReadIniFile(LPCTSTR fileName, IniHashMap* keyMap, TCHAR*& pBuffer);

	CString GetString(LPCTSTR sKey, LPCTSTR sDefault);
	int GetInt(LPCTSTR sKey, int nDefault, int nMin, int nMax);
	double GetDouble(LPCTSTR sKey, double dDefault, double dMin, double dMax);
	bool GetBool(LPCTSTR sKey, bool bDefault);
	CRect GetRect(LPCTSTR sKey, const CRect& defaultRect);
	CSize GetSize(LPCTSTR sKey, const CSize& defaultSize);
	COLORREF GetColor(LPCTSTR sKey, COLORREF defaultColor);
	Helpers::EAutoZoomMode GetAutoZoomMode(LPCTSTR sKey, Helpers::EAutoZoomMode defaultZoomMode);
	LPCTSTR GetAutoZoomModeString(Helpers::EAutoZoomMode autoZoomMode);
	// F-H07: these return false when the INI write fails
	// (WritePrivateProfileString returns 0). Callers that must not lose
	// settings check the result; other callers ignore it, as before.
	bool WriteString(LPCTSTR sKey, LPCTSTR sString);
	bool WriteDouble(LPCTSTR sKey, double dValue);
	bool WriteBool(LPCTSTR sKey, bool bValue);
	bool WriteInt(LPCTSTR sKey, int nValue);

	CSettingsProvider(void);
};
