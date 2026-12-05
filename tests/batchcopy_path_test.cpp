/*  batchcopy_path_test.cpp - regression cases for BatchCopyPath.h.
 *
 *  B9 (F-M05/F-M09): the batch-rename path decisions, pinned as pure string
 *  logic (src/JPEGView/BatchCopyPath.h, plain C++17, no MFC):
 *
 *    (1) F-M05: IsCopyNeeded compared only a prefix of the target name
 *        against the current directory, so a target in an ancestor directory
 *        was misjudged as a same-directory rename (C:\A is a prefix of
 *        C:\A\B). IsSameDirectory must compare whole directory strings:
 *        ancestor, subdir, sibling-with-shared-prefix and root targets are
 *        all NOT the same directory; only the same directory, spelled with
 *        different case, slashes or a trailing separator, is.
 *    (2) F-M09: the confirmation dialog counts the folder chains phase 2
 *        will create. TopmostMissingAncestor must return the outermost
 *        missing ancestor (not the immediate parent), and
 *        CountMissingTopmostDirs must deduplicate chains that share that
 *        ancestor, case-insensitively.
 *    (3) The composition the dialog and IsCopyNeeded both use: copy unless
 *        the target's directory is the current directory.
 *
 *  The "exists" predicate is faked with a fixed set of present directories,
 *  so no disk state is involved.
 *
 *  Exit code 0 = all checks passed, 1 = at least one failed.
 */

#include "BatchCopyPath.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

void Check(bool ok, const char* what) {
	++g_checks;
	if (!ok) {
		++g_failures;
		std::printf("FAIL  %s\n", what);
	}
}

// The classification IsCopyNeeded makes, minus the %pictures% substitution
// and the GetFullPathName canonicalisation (both Windows-only): no separator
// means same-directory rename, otherwise copy unless the target directory
// is the current directory.
bool CopyNeeded(const char* target, const char* currentDir) {
	if (std::strchr(target, '\\') == nullptr && std::strchr(target, '/') == nullptr) {
		return false;
	}
	return !Helpers::IsSameDirectory(Helpers::DirectoryOf(target).c_str(), currentDir);
}

// The fake models Windows GetFileAttributes: directory lookup is
// case-insensitive, so the set is matched with ASCII case folding.
bool ExistsIn(const std::vector<std::string>& present, const char* path) {
	std::string lowerPath(path);
	for (size_t i = 0; i < lowerPath.size(); i++) {
		if (lowerPath[i] >= 'A' && lowerPath[i] <= 'Z') lowerPath[i] = (char)(lowerPath[i] - 'A' + 'a');
	}
	for (size_t i = 0; i < present.size(); i++) {
		std::string lowerEntry = present[i];
		for (size_t k = 0; k < lowerEntry.size(); k++) {
			if (lowerEntry[k] >= 'A' && lowerEntry[k] <= 'Z') lowerEntry[k] = (char)(lowerEntry[k] - 'A' + 'a');
		}
		if (lowerEntry == lowerPath) {
			return true;
		}
	}
	return false;
}

void TestIsSameDirectory() {
	// F-M05: the ancestor direction is the bug - the old prefix compare
	// returned "same" here because C:\A is a prefix of C:\A\B.
	Check(!Helpers::IsSameDirectory("C:\\A", "C:\\A\\B"),
		"ancestor dir C:\\A vs current C:\\A\\B is NOT the same directory");
	Check(Helpers::IsSameDirectory("C:\\A\\B", "C:\\A\\B"),
		"same dir is the same directory");
	Check(!Helpers::IsSameDirectory("C:\\A\\B\\Sub", "C:\\A\\B"),
		"subdir is NOT the same directory");
	Check(!Helpers::IsSameDirectory("C:\\Photos2", "C:\\Photos"),
		"sibling with a shared prefix (Photos2 vs Photos) is NOT the same directory");
	Check(Helpers::IsSameDirectory("c:\\a\\b", "C:\\A\\B"),
		"case-different spelling is the same directory");
	Check(!Helpers::IsSameDirectory("C:\\", "C:\\A\\B"),
		"root target vs current C:\\A\\B is NOT the same directory");
	Check(Helpers::IsSameDirectory("C:\\A\\B\\", "C:\\A\\B"),
		"trailing separator is ignored");
	Check(Helpers::IsSameDirectory("C:/A/B", "C:\\A\\B"),
		"slash direction is ignored");
	Check(Helpers::IsSameDirectory("C:\\A", "C:\\A\\"),
		"trailing separator on either side is ignored");
	Check(!Helpers::IsSameDirectory("C:\\A\\B", "C:\\A\\B\\C"),
		"current dir being an ancestor of the target is NOT the same directory");
}

void TestDirectoryOf() {
	Check(Helpers::DirectoryOf("C:\\A\\x.jpg") == "C:\\A",
		"DirectoryOf C:\\A\\x.jpg is C:\\A");
	Check(Helpers::DirectoryOf("x.jpg").empty(),
		"DirectoryOf of a bare file name is empty");
	Check(Helpers::DirectoryOf("C:\\x.jpg") == "C:",
		"DirectoryOf C:\\x.jpg is C:");
	Check(Helpers::DirectoryOf("..\\renamed_1.jpg") == "..",
		"DirectoryOf ..\\renamed_1.jpg is ..");
	Check(Helpers::DirectoryOf("C:/A/x.jpg") == "C:/A",
		"DirectoryOf keeps the slash style, only the last separator matters");
	Check(Helpers::DirectoryOf((const char*)nullptr).empty(),
		"DirectoryOf NULL is empty");
}

void TestTopmostMissingAncestor() {
	const std::vector<std::string> present = {"C:", "C:\\A"};
	auto exists = [&present](const char* path) { return ExistsIn(present, path); };
	Check(Helpers::TopmostMissingAncestor("C:\\A\\B\\C", exists) == "C:\\A\\B",
		"topmost missing ancestor of C:\\A\\B\\C (C:\\A exists) is C:\\A\\B");
	Check(Helpers::TopmostMissingAncestor("C:\\A", exists).empty(),
		"existing dir has no missing ancestor");
	Check(Helpers::TopmostMissingAncestor("C:\\X\\Y", exists) == "C:\\X",
		"topmost missing ancestor of C:\\X\\Y (only C: exists) is C:\\X");
	Check(Helpers::TopmostMissingAncestor("C:\\A\\B", exists) == "C:\\A\\B",
		"topmost missing ancestor of C:\\A\\B is C:\\A\\B itself");
	Check(Helpers::TopmostMissingAncestor("C:", exists).empty(),
		"existing root has no missing ancestor");
	// No D: drive at all: the walk stops at the drive itself, exactly like
	// the old inline phase-2 loop did (it breaks when there is no separator).
	const std::vector<std::string> noDrive;
	auto existsNone = [&noDrive](const char* path) { return ExistsIn(noDrive, path); };
	Check(Helpers::TopmostMissingAncestor("D:\\New", existsNone) == "D:",
		"topmost missing ancestor of D:\\New with no D: drive is D:");
}

void TestCountMissingTopmostDirs() {
	const std::vector<std::string> present = {"C:"};
	auto exists = [&present](const char* path) { return ExistsIn(present, path); };
	Check(Helpers::CountMissingTopmostDirs(
			std::vector<std::string>{"C:\\New\\Sub1", "C:\\New\\Sub2", "C:\\Other"}, exists) == 2,
		"two files into New\\Sub1/Sub2 plus one into Other count as 2 folder chains");
	Check(Helpers::CountMissingTopmostDirs(
			std::vector<std::string>{"c:\\new\\a", "C:\\NEW\\b"}, exists) == 1,
		"same chain spelled with different case counts once");
	const std::vector<std::string> withA = {"C:", "C:\\A"};
	auto existsWithA = [&withA](const char* path) { return ExistsIn(withA, path); };
	Check(Helpers::CountMissingTopmostDirs(std::vector<std::string>{"C:\\A"}, existsWithA) == 0,
		"existing target dir counts as 0 folders");
	Check(Helpers::CountMissingTopmostDirs(std::vector<std::string>{}, exists) == 0,
		"no targets count as 0 folders");
	Check(Helpers::CountMissingTopmostDirs(
			std::vector<std::string>{"C:\\New", "C:\\New"}, exists) == 1,
		"the same target dir twice counts once");
}

void TestCopyNeededComposition() {
	// F-M05, end to end at the pure level: the ancestor target must copy.
	Check(CopyNeeded("C:\\A\\x.jpg", "C:\\A\\B"),
		"ancestor target C:\\A\\x.jpg from C:\\A\\B needs a copy");
	Check(!CopyNeeded("C:\\A\\B\\x.jpg", "C:\\A\\B"),
		"same-directory target needs a rename, not a copy");
	Check(CopyNeeded("..\\renamed_1.jpg", "C:\\A\\B"),
		"relative ..\\ target from C:\\A\\B needs a copy");
	Check(CopyNeeded("sub\\x.jpg", "C:\\A\\B"),
		"relative subdir target needs a copy");
	Check(!CopyNeeded("x.jpg", "C:\\A\\B"),
		"bare file name needs a rename, not a copy");
}

} // namespace

int main() {
	std::printf("batchcopy_path_test\n");
	TestIsSameDirectory();
	TestDirectoryOf();
	TestTopmostMissingAncestor();
	TestCountMissingTopmostDirs();
	TestCopyNeededComposition();

	if (g_failures == 0) {
		std::printf("PASS  %d checks\n", g_checks);
		return 0;
	}
	std::printf("FAILED  %d of %d checks\n", g_failures, g_checks);
	return 1;
}
