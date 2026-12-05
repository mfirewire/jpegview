#include "StdAfx.h"
#include "HashCompareLPCTSTR.h"

// the hash function (string hash)
// F-L49: the hash folds case (_totlower) so that it agrees with the
// case-insensitive compare below: a hash_map lookup hashes the key
// first and only compares within the bucket, so a hash that kept case
// would miss an entry stored under a different case even though the
// compare would call them equal. Hash and compare must stay in sync.
size_t CHashCompareLPCTSTR::operator( )(const LPCTSTR& Key) const {
	size_t nHash = 0;
	int nCnt = 0;
	while (Key[nCnt] != 0 && nCnt++ < 16) {
		nHash += _totlower(Key[nCnt]);
		nHash = (nHash << 8) + nHash;
	}
	return nHash;
}

// compare function
// F-L49: case-insensitive, matching the hash above.
bool CHashCompareLPCTSTR::operator( )(const LPCTSTR& _Key1, const LPCTSTR& _Key2) const {
	return _tcsicmp(_Key1, _Key2) < 0;
}