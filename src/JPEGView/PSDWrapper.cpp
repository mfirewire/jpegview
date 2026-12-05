/*  This file uses code adapted from SAIL (https://github.com/HappySeaFox/sail/blob/master/src/sail-codecs/psd/psd.c)
	See the original copyright notice below:

	Copyright (c) 2022 Dmitry Baryshev

	The MIT License

	Permission is hereby granted, free of charge, to any person obtaining a copy
	of this software and associated documentation files (the "Software"), to deal
	in the Software without restriction, including without limitation the rights
	to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
	copies of the Software, and to permit persons to whom the Software is
	furnished to do so, subject to the following conditions:

	The above copyright notice and this permission notice shall be included in all
	copies or substantial portions of the Software.

	THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
	IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
	FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
	AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
	LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
	OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
	SOFTWARE.
*/

/* Documentation of the PSD file format can be found here: https://www.adobe.com/devnet-apps/photoshop/fileformatashtml/
	Tags can also be found here: https://exiftool.org/TagNames/Photoshop.html

	Useful image resources:
	0x0409 1033 (Photoshop 4.0) Thumbnail resource for Photoshop 4.0 only.See See Thumbnail resource format.
	0x040C 1036 (Photoshop 5.0) Thumbnail resource(supersedes resource 1033).See See Thumbnail resource format.
	0x040F 1039 (Photoshop 5.0) ICC Profile.The raw bytes of an ICC(International Color Consortium) format profile.See ICC1v42_2006 - 05.pdf in the Documentation folder and icProfileHeader.h in Sample Code\Common\Includes .
	0x0411 1041 (Photoshop 5.0) ICC Untagged Profile. 1 byte that disables any assumed profile handling when opening the file. 1 = intentionally untagged.
	0x0417 1047 (Photoshop 6.0) Transparency Index. 2 bytes for the index of transparent color, if any.
	0x0419 1049 (Photoshop 6.0) Global Altitude. 4 byte entry for altitude
	0x041D 1053 (Photoshop 6.0) Alpha Identifiers. 4 bytes of length, followed by 4 bytes each for every alpha identifier.
	Get alpha identifier and look at its index number, if not 0 abort
	0x0421 1057 (Photoshop 6.0) Version Info. 4 bytes version, 1 byte hasRealMergedData, Unicode string : writer name, Unicode string : reader name, 4 bytes file version.
	0x0422 1058 (Photoshop 7.0) EXIF data 1. See http://www.kodak.com/global/plugins/acrobat/en/service/digCam/exifStandard2.pdf
	0x0423 1059 (Photoshop 7.0) EXIF data 3. See http://www.kodak.com/global/plugins/acrobat/en/service/digCam/exifStandard2.pdf
	Not sure what 0x0423 is.
*/

#include "stdafx.h"
#include "PSDWrapper.h"
#include "MaxImageDef.h"
#include "Helpers.h"
#include "TJPEGWrapper.h"
#include "ICCProfileTransform.h"
#include "SettingsProvider.h"
#include "YmckDecode.h"
#include "PsdHdr.h"
#include "PsdIcc.h"
#include "HdrToneMap.h"

#include <vector>

#define PSD_HEADER_SIZE 26

// F-L28: same 16 MB ICC cap as the JPEG side (Helpers.cpp
// MAX_ICC_PROFILE_SIZE, which is static to that file). An over-large ICC
// resource is skipped, not allocated: the common advance at the end of the
// resource loop skips it by padded size, and pICCProfile stays NULL, so the
// file loads as if it had no ICC profile -- the same fallback as a failed
// allocation below.
static const unsigned int MAX_PSD_ICC_PROFILE_SIZE = 16 * 1024 * 1024;

// Throw exception if bShouldThrow is true. Setting a breakpoint in here is useful for debugging
static inline void ThrowIf(bool bShouldThrow) {
	if (bShouldThrow) {
		throw 1;
	}
}

// Read exactly sz bytes of the file into p
static inline void ReadFromFile(void* dst, HANDLE file, DWORD sz) {
	unsigned int nNumBytesRead;
	ThrowIf(!(::ReadFile(file, dst, sz, (LPDWORD)&nNumBytesRead, NULL) && nNumBytesRead == sz));
}

// Read and return an unsigned 64-bit int from file
static inline unsigned long long ReadUInt64FromFile(HANDLE file) {
	unsigned long long val;
	ReadFromFile(&val, file, 8);
	return _byteswap_uint64(val);
}

// Read and return an unsigned int from file
static inline unsigned int ReadUIntFromFile(HANDLE file) {
	unsigned int val;
	ReadFromFile(&val, file, 4);
	return _byteswap_ulong(val);
}

// Read and return an unsigned short from file
static inline unsigned short ReadUShortFromFile(HANDLE file) {
	unsigned short val;
	ReadFromFile(&val, file, 2);
	return _byteswap_ushort(val);
}

// Read and return an unsigned char from file
static inline unsigned char ReadUCharFromFile(HANDLE file) {
	unsigned char val;
	ReadFromFile(&val, file, 1);
	return val;
}

// Move file pointer by offset from current position
static inline void SeekFile(HANDLE file, LONG offset) {
	ThrowIf(::SetFilePointer(file, offset, NULL, FILE_CURRENT) == INVALID_SET_FILE_POINTER);
}

// Move file pointer to offset from beginning of file
static inline void SeekFileFromStart(HANDLE file, LONG offset) {
	ThrowIf(::SetFilePointer(file, offset, NULL, FILE_BEGIN) == INVALID_SET_FILE_POINTER);
}

// Get current position in the file
static inline unsigned int TellFile(HANDLE file) {
	unsigned int ret = ::SetFilePointer(file, 0, NULL, FILE_CURRENT);
	ThrowIf(ret == INVALID_SET_FILE_POINTER);
	return ret;
}

CJPEGImage* PsdReader::ReadImage(LPCTSTR strFileName, bool& bOutOfMemory, bool& bSizeLimitExceeded)
{
	HANDLE hFile;
	hFile = ::CreateFile(strFileName, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
	if (hFile == INVALID_HANDLE_VALUE) {
		return NULL;
	}
	char* pBuffer = NULL;
	float* pLinearRgb = NULL;
	unsigned char* pAlphaBuf = NULL;
	void* pPixelData = NULL;
	void* pEXIFData = NULL;
	char* pICCProfile = NULL;
	unsigned int nICCProfileSize = 0;
	void* transform = NULL;
	CJPEGImage* Image = NULL;
	try {
		long long nFileSize = Helpers::GetFileSize(hFile);
		ThrowIf(nFileSize > MAX_PSD_FILE_SIZE);

		// Skip file signature
		SeekFile(hFile, 4);

		// Read version: 1 for PSD, 2 for PSB
		unsigned short nVersion = ReadUShortFromFile(hFile);
		ThrowIf(nVersion != 1 && nVersion != 2);

		// Check reserved bytes
		char pReserved[6];
		ReadFromFile(pReserved, hFile, 6);
		ThrowIf(memcmp(pReserved, "\0\0\0\0\0\0", 6));

		// Read number of channels
		unsigned short nRealChannels = ReadUShortFromFile(hFile);
		// PSD/PSB carry at most 56 channels; a larger value can only come
		// from a malformed header, and it feeds the RLE table skip below.
		ThrowIf(nRealChannels > 56);

		// Read width and height
		unsigned int nHeight = ReadUIntFromFile(hFile);
		unsigned int nWidth = ReadUIntFromFile(hFile);
		// R-04/P2-5: exceeding the pixel cap is a size-limit rejection, not out-of-memory.
		if ((double)nHeight * nWidth > (double)CSettingsProvider::This().MaxImagePixels()) {
			bSizeLimitExceeded = true;
		}
		ThrowIf(bSizeLimitExceeded || max(nHeight, nWidth) > MAX_IMAGE_DIMENSION || !min(nHeight, nWidth));

		// PSD can have bit depths of 1, 2, 4, 8, 16, 32
		unsigned short nBitDepth = ReadUShortFromFile(hFile);
		// F-03 (known limitation, narrowed): 16-bit and 32-bit RGB and
		// grayscale PSDs are now supported via the PSD HDR path below
		// (PsdHdr decode + HdrToneMap); 1/2/4-bit depths are still
		// rejected here, and 16/32-bit indexed-color, bitmap, CMYK,
		// Lab, multichannel and duotone files are rejected at the
		// colour-mode check below. ZIP stays rejected on the 8-bit path.
		ThrowIf(nBitDepth != 8 && nBitDepth != 16 && nBitDepth != 32);

		
		// Read color mode
		// Bitmap = 0; Grayscale = 1; Indexed = 2; RGB = 3; CMYK = 4; Multichannel = 7; Duotone = 8; Lab = 9.
		// F-03 (known limitation): Bitmap (0) and Indexed (2) have no case below, so nChannels stays 0 and the file is rejected; no palette/bitmap path is implemented.
		// TODO: NegateCMYK
		unsigned short nChannels = 0;
		unsigned short nColorMode = ReadUShortFromFile(hFile);
		switch (nColorMode) {
			case MODE_Grayscale:
			case MODE_Duotone:
				nChannels = min(nRealChannels, 1);
				break;
			case MODE_Multichannel:
				nChannels = min(nRealChannels, 3);
				break;
			case MODE_Lab:
			case MODE_RGB:
				nChannels = min(nRealChannels, 4);
				break;
			case MODE_CMYK:
				nChannels = min(nRealChannels, 5);
				break;
		}
		if (nChannels == 2) {
			nChannels = 1;
		}
		ThrowIf(!nChannels);

		// PSD HDR scope: 16/32-bit is supported only for RGB (3 or 4
		// channels) and grayscale (1 channel). Any other mode at
		// 16/32-bit keeps the F-03 rejection; PsdHdr rejects those
		// modes too, but failing here keeps the rejection at the same
		// place the 8-bit path rejects unsupported modes. bHdrAlpha
		// is decided in the HDR branch below, once bUseAlpha is final.
		const bool bIsHdr = (nBitDepth == 16 || nBitDepth == 32);
		bool bHdrAlpha = false;
		if (bIsHdr) {
			const bool bHdrModeOk = (nColorMode == MODE_RGB && (nRealChannels == 3 || nRealChannels == 4)) ||
				(nColorMode == MODE_Grayscale && nRealChannels == 1);
			ThrowIf(!bHdrModeOk);
		}

		// Skip color mode data
		unsigned int nColorDataSize = ReadUIntFromFile(hFile);
		ThrowIf((unsigned __int64)nColorDataSize > (unsigned __int64)nFileSize - (PSD_HEADER_SIZE + 4));
		SeekFile(hFile, nColorDataSize);

		// Read resource section size
		unsigned int nResourceSectionSize = ReadUIntFromFile(hFile);
		ThrowIf((unsigned __int64)nResourceSectionSize > (unsigned __int64)nFileSize - TellFile(hFile));
		// P2-1: end of the resource section; the loop below must not read past it.
		unsigned __int64 sectionEnd = (unsigned __int64)TellFile(hFile) + nResourceSectionSize;

		// This default value should detect alpha channels for PSDs created by programs which don't save alpha identifiers (e.g. Krita, GIMP)
		bool bUseAlpha = nChannels >= 4;

		for (;;) {
			// P2-1: stop at the end of the resource section.
			unsigned int nLoopStartPos = TellFile(hFile);
			if (nLoopStartPos >= sectionEnd) break;
			// Resource block signature
			try {
				if (ReadUIntFromFile(hFile) != 0x3842494D) { // "8BIM"
					break;
				}
			} catch (...) {
				break;
			}

			// Resource ID
			unsigned short nResourceID = ReadUShortFromFile(hFile);

			// Skip Pascal string (padded to be even length)
			unsigned char nStringSize = ReadUCharFromFile(hFile);
			SeekFile(hFile, nStringSize | 1);

			// Resource size
			unsigned int nResourceSize = ReadUIntFromFile(hFile);

			// P2-1: the padded resource must fit in the remaining section bytes.
			// The header may straddle the section end (oversized Pascal-string
			// skip), so reject that before the subtraction below can wrap.
			unsigned __int64 nPosAfterSize = TellFile(hFile);
			ThrowIf(nPosAfterSize > sectionEnd);
			unsigned __int64 nRemaining = sectionEnd - nPosAfterSize;
			ThrowIf((((unsigned __int64)nResourceSize + 1) & ~1ULL) > nRemaining);

			// Parse image resources
			switch (nResourceID) {
				case 0x040F: // ICC Profile
					// P3-2: first profile wins (same as the EXIF branch
					// below); later duplicates are skipped, not leaked.
					// F-L28: an ICC resource over 16 MB is rejected here
					// (skipped, not allocated): the common advance at the
					// end of the loop skips it by padded size, and
					// pICCProfile stays NULL, so the file loads as if it
					// had no ICC profile -- the same fallback as a failed
					// allocation below.
					if (pICCProfile == NULL && nResourceSize <= MAX_PSD_ICC_PROFILE_SIZE) {
						pICCProfile = new(std::nothrow) char[nResourceSize];
						if (pICCProfile != NULL) {
							ReadFromFile(pICCProfile, hFile, nResourceSize);
							SeekFile(hFile, -nResourceSize);
							nICCProfileSize = nResourceSize;
						}
					}
					break;
				case 0x041D: // 0x041D 1053 (Photoshop 6.0) Alpha Identifiers. 4 bytes of length, followed by 4 bytes each for every alpha identifier.
					if (bUseAlpha) {
						bUseAlpha = false;
						int i = 0;
						while (i < nResourceSize / 4) {
							i++;
							if (ReadUIntFromFile(hFile) == 0) {
								bUseAlpha = true;
								break;
							}
						}
						SeekFile(hFile, -i * 4);
					}
					break;
				case 0x0421: // 0x0421 1057 (Photoshop 6.0) Version Info. 4 bytes version, 1 byte hasRealMergedData, Unicode string : writer name, Unicode string : reader name, 4 bytes file version.
					if (nResourceSize >= 5) {
						ReadUIntFromFile(hFile);
						// See https://exiftool.org/forum/index.php?topic=12897.0
						ThrowIf(!ReadUCharFromFile(hFile));
						SeekFile(hFile, -5);
					}
					break;
				case 0x0422: // 0x0422 1058 (Photoshop 7.0) EXIF data 1. See http://www.kodak.com/global/plugins/acrobat/en/service/digCam/exifStandard2.pdf
				case 0x0423: // 0x0423 1059 (Photoshop 7.0) EXIF data 3. See http://www.kodak.com/global/plugins/acrobat/en/service/digCam/exifStandard2.pdf
					if (pEXIFData == NULL && nResourceSize < 65526) {
						pEXIFData = new(std::nothrow) char[nResourceSize + 10];
						if (pEXIFData != NULL) {
							memcpy(pEXIFData, "\xFF\xE1\0\0Exif\0\0", 10);
							*((unsigned short*)pEXIFData + 1) = _byteswap_ushort(nResourceSize + 8);
							ReadFromFile((char*)pEXIFData + 10, hFile, nResourceSize);
							SeekFile(hFile, -nResourceSize);
						}
					}
					break;
			}

			// Skip resource data (padded to be even length)
			SeekFile(hFile, (nResourceSize + 1) & -2);
			// P2-1 (defence in depth): every iteration must make progress.
			ThrowIf(TellFile(hFile) <= nLoopStartPos);
		}
		
		// Go back to start of file
		SeekFileFromStart(hFile, (LONG)(PSD_HEADER_SIZE + 4 + (unsigned __int64)nColorDataSize + 4 + nResourceSectionSize));

		// Skip Layer and Mask Info section
		unsigned long long nLayerSize;
		if (nVersion == 2) {
			nLayerSize = ReadUInt64FromFile(hFile);
		} else {
			nLayerSize = ReadUIntFromFile(hFile);
		}
		// P2-D3: the layer-section length comes from the file; a value
		// larger than the file itself can only be corrupt, and the seeks
		// below take it as a LONG (truncating a 64-bit PSB value, e.g.
		// 0x100000002 seeks to 2). Reject here instead of seeking.
		ThrowIf(nLayerSize > nFileSize);
		unsigned char nLayerSizeBytes = 4 * nVersion;
		// The layer count lives inside the section, after its length
		// field, so it only exists when the section is long enough to
		// hold it. A flattened file has an empty section (nLayerSize
		// == 0) with no layer info at all: reading a count there would
		// take the compression field and the first image bytes as a
		// bogus count and decide alpha use from garbage. With no layers
		// bUseAlpha is unchanged and the file position is already on
		// the compression field; a malformed short section is skipped
		// without reading a count.
		if (nLayerSize >= 2 + nLayerSizeBytes) {
			SeekFile(hFile, nLayerSizeBytes);
			short nLayerCount = ReadUShortFromFile(hFile);
			bUseAlpha = bUseAlpha && (nLayerCount <= 0);
			SeekFile(hFile, nLayerSize - 2 - nLayerSizeBytes);
		} else if (nLayerSize > 0) {
			SeekFile(hFile, (LONG)nLayerSize);
		}

		// Compression. 0 = Raw Data, 1 = RLE compressed, 2 = ZIP without prediction, 3 = ZIP with prediction.
		unsigned short nCompressionMethod = ReadUShortFromFile(hFile);
		// F-03 (known limitation, narrowed): ZIP without/with prediction
		// (2/3) is supported only on the PSD HDR path (16/32-bit, where
		// PsdHdr inflates it); an 8-bit ZIP PSD is still rejected here -
		// the 8-bit loops below cannot decompress ZIP.
		ThrowIf(nCompressionMethod != COMPRESSION_RLE && nCompressionMethod != COMPRESSION_None &&
			!(bIsHdr && (nCompressionMethod == COMPRESSION_ZipWithoutPrediction || nCompressionMethod == COMPRESSION_ZipWithPrediction)));

		unsigned int nImageDataSize = nFileSize - TellFile(hFile);
		pBuffer = new(std::nothrow) char[nImageDataSize];
		if (pBuffer == NULL) {
			bOutOfMemory = true;
			ThrowIf(true);
		}
		ReadFromFile(pBuffer, hFile, nImageDataSize);

		if (bIsHdr) {
			// PSD HDR: 16/32-bit RGB/grayscale. Decode the planar image
			// data to linear-float RGB here (PsdHdr); the tone map into
			// the 8-bit BGRA pPixelData happens in the bIsHdr arm below,
			// once the shared block has allocated it at the right
			// stride. The 8-bit decompress loops and the post-tone-map
			// ICC transform are skipped on this path (see the bIsHdr
			// guards below): the tone-mapped output is already sRGB,
			// so applying the file profile on top of it would
			// double-convert. The ICC profile IS used on this path,
			// but earlier: PsdIcc builds a ColorSpace from it below,
			// and DecodeImageData linearizes with the file's TRC and
			// converts the primaries to linear sRGB before the tone
			// map (H-02). A missing/unparseable/sRGB profile yields
			// NULL and the pre-H-02 sRGB behaviour. EXIF was already
			// parsed in the resource loop above and is kept.
			// nHdrChannels is the number of planes in the file data:
			// RGB is 3 or 4 (checked above); grayscale is 1 - a
			// grayscale file with an alpha plane (2 channels) keeps
			// the F-03 rejection, PsdHdr only takes 1 grey channel.
			const int nHdrChannels = (nColorMode == MODE_RGB) ? (int)nRealChannels : 1;
			// The 4th plane is alpha only when bUseAlpha says so (alpha
			// identifiers, or their absence); a 4-channel file whose
			// 4th plane is not alpha is decoded with channels = 4 but
			// rendered as 4-channel BGRA with opaque alpha (H-01),
			// the same colours as the 8-bit path dropping the plane.
			// PsdHdr decodes (and discards) the alpha plane in that
			// case, so ZIP stays consistent.
			bHdrAlpha = (nColorMode == MODE_RGB && nHdrChannels == 4 && bUseAlpha);
			// Grayscale HDR renders as 4-channel BGRA with opaque
			// alpha (PsdHdr already replicates the grey plane to
			// R = G = B; H-01 stores every HDR image as BGRA),
			// unlike the 8-bit grayscale path which yields
			// nChannels = 1: CJPEGImage handles 4 channels fine,
			// and the alpha blend below is a no-op for the opaque
			// alpha, so the tone-mapped output stays identical to
			// an RGB rendering of the same grey.
			nChannels = (unsigned short)(bHdrAlpha ? 4 : 3);
			size_t nLinearBytes = 0;
			if (!IsImageBufferSizeOk((size_t)nWidth * 3 * sizeof(float), (size_t)nHeight, &nLinearBytes)) {
				bSizeLimitExceeded = true;
				ThrowIf(true);
			}
			pLinearRgb = new(std::nothrow) float[nLinearBytes / sizeof(float)];
			if (pLinearRgb == NULL) {
				bOutOfMemory = true;
				ThrowIf(true);
			}
			if (bHdrAlpha) {
				size_t nAlphaBytes = 0;
				if (!IsImageBufferSizeOk((size_t)nWidth, (size_t)nHeight, &nAlphaBytes)) {
					bSizeLimitExceeded = true;
					ThrowIf(true);
				}
				pAlphaBuf = new(std::nothrow) unsigned char[nAlphaBytes];
				if (pAlphaBuf == NULL) {
					bOutOfMemory = true;
					ThrowIf(true);
				}
			}
			// A decode failure rejects the file exactly as the F-03
			// gates above do (throw -> Image stays NULL, no crash,
			// no garbage pixels); pLinearRgb/pAlphaBuf are freed in
			// the cleanup at the end of this function.
			// H-02: colour space for the HDR decode, from the ICC
		// profile (0x040F resource) read above. hdrTrcStorage
		// must outlive the DecodeImageData call below (the TRC
		// tables point into it); pICCProfile is freed at the end
		// of this function, after the call, but BuildColorSpace
		// copies what it needs, so it retains no profile pointer.
			PsdHdr::ColorSpace hdrColorSpace;
			std::vector<float> hdrTrcStorage;
			const PsdHdr::ColorSpace* pHdrColorSpace = NULL;
			if (pICCProfile != NULL && nICCProfileSize > 0) {
				if (PsdIcc::BuildColorSpace((const uint8_t*)pICCProfile, nICCProfileSize, hdrColorSpace, hdrTrcStorage))
					pHdrColorSpace = &hdrColorSpace;
			}
			if (!PsdHdr::DecodeImageData((const unsigned char*)pBuffer, (size_t)nImageDataSize, (int)nWidth, (int)nHeight, nHdrChannels, (int)nColorMode, (int)nBitDepth, (int)nCompressionMethod, (int)nVersion, pLinearRgb, bHdrAlpha ? pAlphaBuf : NULL, (size_t)nWidth, pHdrColorSpace)) {
				ThrowIf(true);
			}
		}

		if (!bUseAlpha && nColorMode != MODE_CMYK) {
			nChannels = min(nChannels, 3);
		}

		// Apply ICC Profile
		// (the post-tone-map transform is skipped on the PSD HDR
		// path: the tone-mapped output is already sRGB. The ICC
		// profile itself is NOT ignored there -- the HDR branch
		// above already used it to linearize and convert the
		// primaries to linear sRGB before tone mapping, H-02.)
		if (!bIsHdr && nChannels >= 3) {
			if (nColorMode == MODE_Lab) {
				transform = ICCProfileTransform::CreateTransform(pICCProfile, nICCProfileSize, nChannels == 4 ? ICCProfileTransform::FORMAT_LabA : ICCProfileTransform::FORMAT_Lab);
				if (transform == NULL) {
					// F-M21: no profile is normal (CreateTransform returns NULL
					// for it by design, and Lab falls back to the L plane);
					// log only when a profile exists but no transform could
					// be built for it.
					if (pICCProfile != NULL && nICCProfileSize > 0)
						ICCProfileTransform::LogTransformFailure(_T("PSD"), _T("CreateTransform"), nICCProfileSize);
					// F-M22 (reviewed): fall back to the Lightness plane as
					// grayscale. This is set BEFORE nRowSize and the decompress
					// loops below, so only channel 0 is read and CJPEGImage's
					// Convert1To4Channels uses the same DoPadding(nWidth,4)
					// stride: the row layouts do match. The old report's
					// "channel count changed without repacking pixels" was
					// incorrect. The only real limitation is a silent loss of
					// the a/b channels, with no user-visible warning.
					nChannels = 1;
				}
			} else if (nColorMode == MODE_RGB) {
				transform = ICCProfileTransform::CreateTransform(pICCProfile, nICCProfileSize, nChannels == 4 ? ICCProfileTransform::FORMAT_BGRA : ICCProfileTransform::FORMAT_BGR);
			} else if (nChannels >= 4 && nColorMode == MODE_CMYK) {
				// Alpha channel in CMYK is disabled; always treat as 4-channel YMCK
				// so the transform format matches the data layout used below.
				nChannels = 4;
				transform = ICCProfileTransform::CreateTransform(pICCProfile, nICCProfileSize, ICCProfileTransform::FORMAT_YMCK);
			}
			// F-M21: the Lab failure above is already logged in its own
			// branch; log a NULL transform here only for the RGB/CMYK
			// modes, and only when a profile was actually present (no
			// profile is normal: CreateTransform returns NULL for it by
			// design, and CMYK falls back to the naive ink formula below).
			if (transform == NULL && nColorMode != MODE_Lab && pICCProfile != NULL && nICCProfileSize > 0)
				ICCProfileTransform::LogTransformFailure(_T("PSD"), _T("CreateTransform"), nICCProfileSize);
		}

		// H-01: the BGRA tone-map variant writes 4 bytes/pixel, so a
		// 3-channel HDR image is stored as 4-channel BGRA with
		// opaque alpha (0xff). The alpha blend below is a no-op for
		// it, and CJPEGImage is created with 4 channels.
		if (bIsHdr && !bHdrAlpha)
			nChannels = 4;

		int nRowSize = Helpers::DoPadding(nWidth * nChannels, 4);
		// nRowSize * nHeight is int arithmetic: 262144 x 65535 is 17GB and wraps.
		size_t allocSize = 0;
		if (!IsImageBufferSizeOk((size_t)nRowSize, (size_t)nHeight, &allocSize)) {
			bSizeLimitExceeded = true;
			ThrowIf(true);
		}
		pPixelData = new(std::nothrow) char[allocSize];
		if (pPixelData == NULL) {
			bOutOfMemory = true;
			ThrowIf(true);
		}
		// TODO: non-8bit, better non-RGB support
		// non-8bit must first be decompressed as arbitrary data
		// TODO: continue next row at end of row bytes (to support corrupt images)
		unsigned char* p = (unsigned char*)pBuffer;
		if (bIsHdr) {
			// Tone-map the linear RGB decoded in the HDR branch above
			// into the 8-bit BGRA pPixelData allocated by the shared
			// block above (nRowSize already matches the 4-channel
			// layout set there). ConvertLinearImageToBgra writes BGRA
			// quads and every byte of them: the alpha byte comes from
			// the alpha plane when present, or 0xff (opaque) for
			// 3-channel HDR, so the existing alpha-blend block below
			// runs unchanged.
			HdrToneMap::ConvertLinearImageToBgra(pLinearRgb, (int)nWidth, (int)nHeight, (size_t)nWidth * 3, (unsigned char*)pPixelData, (size_t)nRowSize, bHdrAlpha ? pAlphaBuf : NULL, 1);
		} else if (nCompressionMethod == COMPRESSION_RLE) {
			// Skip byte counts for scanlines. The table size is computed in
			// 64 bit: nHeight * nRealChannels * 2 * nVersion overflows 32 bit
			// for large headers (65535 x 65535 x 2 x 2 wraps), and the table
			// must fit inside the image data actually read.
			unsigned __int64 nTableSize = (unsigned __int64)nHeight * nRealChannels * (nVersion == 2 ? 4 : 2);
			ThrowIf(nTableSize > nImageDataSize);
			p += (size_t)nTableSize;
			unsigned char* pOffset = p;
			for (unsigned channel = 0; channel < nChannels; channel++) {
				unsigned rchannel;
				if (nColorMode == MODE_Lab) {
					rchannel = channel;
				} else {
					rchannel = (-channel - 2) % nChannels;
				}
				for (unsigned row = 0; row < nHeight; row++) {
					p = pOffset;

					for (unsigned count = 0; count < nWidth; ) {
						unsigned char c;
						ThrowIf(p >= (unsigned char*)pBuffer + nImageDataSize);
						c = *p;
						p += 1;

						if (c > 128) {
							c = ~c + 2;

							ThrowIf(p >= (unsigned char*)pBuffer + nImageDataSize);
							unsigned char value = *p;
							p += 1;

							// ST-05: a PackBits run belongs to one row; a run reaching past the row edge would write into the next row (cross-row corruption). Reject it instead.
							ThrowIf((unsigned)count + c > nWidth);
							for (unsigned i = count; i < count + c; i++) {
								unsigned char* scan = (unsigned char*)pPixelData + row * nRowSize + i * nChannels;
								unsigned char* pixel = scan + rchannel;
								ThrowIf(pixel >= (unsigned char*)pPixelData + allocSize);
								*pixel = value;
							}
						} else if (c < 128) {
							c++;

							// ST-05: see the run-length branch above; a literal run must also end at the row edge.
							ThrowIf((unsigned)count + c > nWidth);
							for (unsigned i = count; i < count + c; i++) {
								ThrowIf(p >= (unsigned char*)pBuffer + nImageDataSize);
								unsigned char value = *p;
								p += 1;

								unsigned char* scan = (unsigned char*)pPixelData + row * nRowSize + i * nChannels;
								unsigned char* pixel = scan + rchannel;
								ThrowIf(pixel >= (unsigned char*)pPixelData + allocSize);
								*pixel = value;
							}
						}

						count += c;
					}

					// The row byte-count entry itself must lie inside the image
					// data; the loop's p checks do not cover this read (pOffset
					// advances from the table, not from p).
					unsigned int nElemSize = (nVersion == 2) ? 4 : 2;
					ThrowIf(((unsigned __int64)channel * nHeight + row) * nElemSize + nElemSize > nImageDataSize);
					// P2-4: validate the row length before advancing pOffset.
					// pOffset stays inside [pBuffer, pBuffer + nImageDataSize]
					// (table check above), so the subtraction cannot underflow
					// and the checked addition cannot wrap the pointer.
					unsigned __int64 nRowLen = (nVersion == 2)
						? _byteswap_ulong(*(unsigned int*)(pBuffer + (channel * nHeight + row) * 4))
						: _byteswap_ushort(*(unsigned short*)(pBuffer + (channel * nHeight + row) * 2));
					ThrowIf(nRowLen > (unsigned __int64)nImageDataSize - (unsigned __int64)(pOffset - (unsigned char*)pBuffer));
					pOffset += (size_t)nRowLen;
#ifdef DEBUG
					if (p != pOffset) {
						WCHAR buf[100];
						swprintf(buf, _T("Misaligned scan line bytes (%+d) for channel %d row %d\n"), p - pOffset, channel, row);
						::OutputDebugString(buf);
					}
#endif
				}
			}
		} else { // No compression
			for (unsigned channel = 0; channel < nChannels; channel++) {
				unsigned rchannel;
				if (nColorMode == MODE_Lab) {
					rchannel = channel;
				} else {
					rchannel = (-channel - 2) % nChannels;
				}
				for (unsigned row = 0; row < nHeight; row++) {
					for (unsigned count = 0; count < nWidth; count++) {
						ThrowIf(p >= (unsigned char*)pBuffer + nImageDataSize);
						unsigned char value = *p;
						p += 1;

						unsigned char* scan = (unsigned char*)pPixelData + row * nRowSize + count * nChannels;
						unsigned char* pixel = scan + rchannel;
						ThrowIf(pixel >= (unsigned char*)pPixelData + allocSize);
						*pixel = value;
					}
				}
			}
		}

		COLORREF backgroundColor = CSettingsProvider::This().ColorTransparency();

		// Skipped on the PSD HDR path (bIsHdr): the tone-mapped output
		// is already sRGB, see the HDR branch above.
		if (!bIsHdr && nColorMode == MODE_CMYK) {
			// Plane polarity lives in YmckDecode.h: PSD stores 255 = no ink and
			// lcms' TYPE_YMCK_8 wants ink amounts, so the plane is inverted
			// exactly once, here, and both paths below work in ink space.
			// Never invert a second time (that is ec8032f) and never drop this
			// call (that is 9746da5); .github/scripts/check_ymck_polarity.py
			// enforces both.
			if (nChannels >= 4)
				YmckDecode::InvertPlaneInPlace(pPixelData, (size_t)nWidth * nHeight, nChannels == 5 ? 5 : 4);

			if (transform != NULL) {
				// S-L5: the nChannels == 5 cases below are dead branches,
				// annotated rather than deleted. CMYK starts with up to 5
				// channels, but the ICC block above forces nChannels = 4
				// for CMYK (alpha is disabled there), so a 5-channel CMYK
				// image never reaches the branch below. They are kept so
				// a future alpha-capable CMYK path can revive the layout
				// deliberately instead of rediscovering it.

				if (nChannels == 5) {
					void* tempBuffer = new(std::nothrow) char[allocSize];
					if (ICCProfileTransform::DoTransform(transform, pPixelData, tempBuffer, nWidth, nHeight, nRowSize)) {
						delete[] pPixelData;
						pPixelData = tempBuffer;
					} else {
						delete[] tempBuffer;
					}
				} else {
					// F-M21: log only when a profile was actually present
					// (transform is non-NULL here, but it may come from
					// the internal CMYK profile with no embedded profile).
					if (!ICCProfileTransform::DoTransform(transform, pPixelData, pPixelData, nWidth, nHeight, nRowSize) &&
						pICCProfile != NULL && nICCProfileSize > 0)
						ICCProfileTransform::LogTransformFailure(_T("PSD"), _T("DoTransform"), nICCProfileSize);
				}
				nChannels -= 1;
			} else if (nChannels == 4) {
				// F-M23: no ICC transform available. Convert the YMCK plane with
				// the same naive ink formula as the JPEG CMYK fallback
				// (ConvertYmckInkToRgbNaive in ImageLoadThread.cpp), instead of
				// treating the K channel as alpha over a black background.
				const size_t outStride = (size_t)Helpers::DoPadding((int)nWidth * 3, 4);
				size_t outBytes = 0;
				unsigned char* pRgb = NULL;
				if (IsImageBufferSizeOk(outStride, (size_t)nHeight, &outBytes))
					pRgb = new(std::nothrow) unsigned char[outBytes];
				if (pRgb != NULL) {
					const unsigned char* p = (const unsigned char*)pPixelData;
					for (size_t y = 0; y < (size_t)nHeight; y++) {
						unsigned char* q = pRgb + y * outStride;
						for (size_t x = 0; x < (size_t)nWidth; x++, p += 4) {
							const YmckDecode::Rgb rgb = YmckDecode::YmckToRgb(p[0], p[1], p[2], p[3]);
							q[x*3+0] = rgb.b; // B from Y
							q[x*3+1] = rgb.g; // G from M
							q[x*3+2] = rgb.r; // R from C
						}
					}
					delete[] (char*)pPixelData;
					pPixelData = pRgb;
					// nChannels MUST become 3: the 4-channel alpha blend below
					// would otherwise read BGR triples as BGRA quads.
					nChannels = 3;
				} else {
					backgroundColor = 0; // keep the old fallback on allocation failure
				}
			} else {
				// P0-1 guard: a malformed CMYK PSD can carry 1 or 3 channels
				// (the header only caps the count at 56 and ThrowIf(!nChannels)
				// rejects zero). There is no 4-byte YMCK plane to invert, so
				// keep the historical K-as-alpha fallback instead of reading
				// past the buffer allocated for nChannels bytes per pixel.
				backgroundColor = 0;
			}
		} else if (!bIsHdr) {
			// F-M21: transform may be NULL here (no profile is normal, and
			// the Lab fallback already logged its CreateTransform failure),
			// so only log a failed transform when one was actually built
			// from a present profile.
			if (transform != NULL && !ICCProfileTransform::DoTransform(transform, pPixelData, pPixelData, nWidth, nHeight, nRowSize) &&
				pICCProfile != NULL && nICCProfileSize > 0)
				ICCProfileTransform::LogTransformFailure(_T("PSD"), _T("DoTransform"), nICCProfileSize);
		}

		if (nChannels == 4) {
			uint32* pImage32 = (uint32*)pPixelData;
			// Multiply alpha value into each AABBGGRR pixel
			for (size_t i = 0; i < (size_t)nWidth * nHeight; i++)
				*pImage32++ = Helpers::AlphaBlendBackground(*pImage32, backgroundColor);
		}

		Image = new CJPEGImage(nWidth, nHeight, pPixelData, pEXIFData, nChannels, 0, IF_PSD, false, 0, 1, 0);
	} catch (...) {
		delete Image;
		Image = NULL;
	}
	::CloseHandle(hFile);
	if (Image == NULL) {
		delete[] pPixelData;
	}
	delete[] pBuffer;
	delete[] pLinearRgb;
	delete[] pAlphaBuf;
	delete[] pEXIFData;
	delete[] pICCProfile;
	ICCProfileTransform::DeleteTransform(transform);
	return Image;
};


CJPEGImage* PsdReader::ReadThumb(LPCTSTR strFileName, bool& bOutOfMemory, bool& bSizeLimitExceeded)
{
	HANDLE hFile;
	hFile = ::CreateFile(strFileName, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
	if (hFile == INVALID_HANDLE_VALUE) {
		return NULL;
	}
	char* pBuffer = NULL;
	void* pPixelData = NULL;
	void* pEXIFData = NULL;
	CJPEGImage* Image = NULL;
	int nWidth, nHeight, nChannels;
	int nJpegSize;
	TJSAMP eChromoSubSampling;

	try {
		long long nFileSize = Helpers::GetFileSize(hFile);

		// Skip file header
		SeekFile(hFile, PSD_HEADER_SIZE);

		// Skip color mode data
		unsigned int nColorDataSize = ReadUIntFromFile(hFile);
		ThrowIf((unsigned __int64)nColorDataSize > (unsigned __int64)nFileSize - (PSD_HEADER_SIZE + 4));
		SeekFile(hFile, nColorDataSize);

		// Skip resource section size
		unsigned int nResourceSectionSize = ReadUIntFromFile(hFile);
		ThrowIf((unsigned __int64)nResourceSectionSize > (unsigned __int64)nFileSize - TellFile(hFile));
		// P2-1: end of the resource section; the loop below must not read past it.
		unsigned __int64 sectionEnd = (unsigned __int64)TellFile(hFile) + nResourceSectionSize;

		for (;;) {
			// P2-1: stop at the end of the resource section.
			unsigned int nLoopStartPos = TellFile(hFile);
			if (nLoopStartPos >= sectionEnd) break;
			// Resource block signature
			try {
				if (ReadUIntFromFile(hFile) != 0x3842494D) { // "8BIM"
					break;
				}
			} catch (...) {
				break;
			}


			unsigned short nResourceID = ReadUShortFromFile(hFile);

			// Skip Pascal string (padded to be even length)
			unsigned char nStringSize = ReadUCharFromFile(hFile);
			SeekFile(hFile, nStringSize | 1);

			// Resource size
			unsigned int nResourceSize = ReadUIntFromFile(hFile);

			// P2-1: the padded resource must fit in the remaining section bytes.
			// The header may straddle the section end (oversized Pascal-string
			// skip), so reject that before the subtraction below can wrap.
			unsigned __int64 nPosAfterSize = TellFile(hFile);
			ThrowIf(nPosAfterSize > sectionEnd);
			unsigned __int64 nRemaining = sectionEnd - nPosAfterSize;
			ThrowIf((((unsigned __int64)nResourceSize + 1) & ~1ULL) > nRemaining);

			// Parse image resources
			switch (nResourceID) {
				case 0x0409: // 0x0409 1033 (Photoshop 4.0) Thumbnail resource for Photoshop 4.0 only. See See Thumbnail resource format.
				case 0x040C: // 0x040C 1036 (Photoshop 5.0) Thumbnail resource (supersedes resource 1033). See See Thumbnail resource format.
					// P3-4: a thumbnail resource shorter than its 28-byte
					// header is truncated/corrupt; plain throw, no flag.
					if (nResourceSize < 28) { ThrowIf(true); }
					// Skip thumbnail resource header
					SeekFile(hFile, 28);

					// Read embedded JPEG thumbnail
					nJpegSize = (int)(nResourceSize - 28);
					if (nJpegSize > MAX_JPEG_FILE_SIZE) {
						bSizeLimitExceeded = true;
						ThrowIf(true);
					}

					// P3-2: last thumbnail wins; free the previous one first.
					delete[] pBuffer;
					pBuffer = new(std::nothrow) char[nJpegSize];
					if (pBuffer == NULL) {
						bOutOfMemory = true;
						ThrowIf(true);
					}

					ReadFromFile(pBuffer, hFile, nJpegSize);
					SeekFile(hFile, -nResourceSize);


					// P3-2: last thumbnail wins; free the previous one first.
					delete[] pPixelData;
					pPixelData = TurboJpeg::ReadImage(nWidth, nHeight, nChannels, eChromoSubSampling, bOutOfMemory, bSizeLimitExceeded, pBuffer, nJpegSize);
					break;

				case 0x0422: // 0x0422 1058 (Photoshop 7.0) EXIF data 1. See http://www.kodak.com/global/plugins/acrobat/en/service/digCam/exifStandard2.pdf
				case 0x0423: // 0x0423 1059 (Photoshop 7.0) EXIF data 3. See http://www.kodak.com/global/plugins/acrobat/en/service/digCam/exifStandard2.pdf
					if (pEXIFData == NULL && nResourceSize < 65526) {
						pEXIFData = new(std::nothrow) char[nResourceSize + 10];
						if (pEXIFData != NULL) {
							memcpy(pEXIFData, "\xFF\xE1\0\0Exif\0\0", 10);
							*((unsigned short*)pEXIFData + 1) = _byteswap_ushort(nResourceSize + 8);
							ReadFromFile((char*)pEXIFData + 10, hFile, nResourceSize);
							SeekFile(hFile, -nResourceSize);
						}
					}
					break;
			}

			// Skip resource data (padded to be even length)
			SeekFile(hFile, (nResourceSize + 1) & -2);
			// P2-1 (defence in depth): every iteration must make progress.
			ThrowIf(TellFile(hFile) <= nLoopStartPos);
		}

		if (pPixelData != NULL) {
			Image = new CJPEGImage(nWidth, nHeight, pPixelData, pEXIFData,
				nChannels, Helpers::CalculateJPEGFileHash(pBuffer, nJpegSize), IF_JPEG_Embedded, false, 0, 1, 0);
			Image->SetJPEGComment(Helpers::GetJPEGComment(pBuffer, nJpegSize));
			Image->SetJPEGChromoSampling(eChromoSubSampling);
		}

	} catch(...) {
		delete Image;
		Image = NULL;
	}
	::CloseHandle(hFile);
	if (Image == NULL) {
		delete[] pPixelData;
	}
	delete[] pEXIFData;
	delete[] pBuffer;
	return Image;
}
