#pragma once

class ICCProfileTransform
{
public:
	enum PixelFormat {
		FORMAT_BGRA,
		FORMAT_RGBA,
		FORMAT_BGR,
		FORMAT_RGB,
		FORMAT_Lab,
		FORMAT_LabA,
		FORMAT_YMCK,
		FORMAT_AKYMC,
		// C,M,Y,K byte order (lcms TYPE_CMYK_8). FORMAT_YMCK is Y,M,C,K;
		// JPEG 2000 stores the planes in C,M,Y,K.
		FORMAT_CMYK,
	};

	// Create a transform from given ICC Profile to standard sRGB color space.
	static void* CreateTransform(
		const void* profile, // pointer to ICC profile
		unsigned int size, // size of ICC profile in bytes
		PixelFormat format // format of input pixels
	);

	// Apply color transform to image. Returns true on success, false otherwise.
	static bool DoTransform(
		void* transform, // ICCP transform
		const void* inputBuffer, // 4-byte BGRA or RGBA input depending on transform pixel format
		void* outputBuffer, // 4-byte BGRA output
		unsigned int width, // width of image in pixels
		unsigned int height, // height of image in pixels
		unsigned int stride=0, // number of bytes per row of pixels in the input, only needed if not equal to width * 4; a non-zero value must be >= width * input bytes-per-pixel or DoTransform returns false
		unsigned int strideOut=0 // S-L2: bytes per output row. 0 derives it from the transform's output format (the historical behaviour); a non-zero value must be >= width * output bytes-per-pixel or DoTransform returns false
	);

	// Free memory associated with the given transform
	static void DeleteTransform(void* transform);

	// Log an ICC transform failure (debug output only, no UI). Callers log
	// only when a profile was actually present: a missing profile is normal
	// (CreateTransform returns NULL for it by design) and must stay silent.
	static void LogTransformFailure(LPCTSTR format, LPCTSTR stage, size_t profileSize);

	// True when handing this profile to CreateTransform would change nothing.
	// Returns true in three cases: there is no profile at all (NULL or size 0);
	// the profile already describes sRGB (its description names sRGB and its
	// primaries and white point all match sRGB); or the profile describes
	// something other than RGB data while the caller's pixels are RGB (lcms2
	// would refuse the transform). Returns false in two cases: the profile
	// cannot be opened (M-ICC1: the caller attempts the conversion anyway,
	// CreateTransform fails cleanly on the same bytes, and the failure is
	// logged), or it is a parseable RGB profile that is not sRGB (a conversion
	// is genuinely needed). Cameras and phones mostly embed sRGB, and skipping
	// those keeps color management free for the common case.
	static bool IsNoTransformNeeded(const void* profile, unsigned int size);

private:
	static const int FLAGS;

	static void* sRGBProfile;
	static void* LabProfile;
	static void* CMYKProfile;

	static void* GetsRGBProfile();
	static void* GetLabProfile();
	static void* GetCMYKProfile();

};
