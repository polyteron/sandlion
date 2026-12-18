#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<glib.h>
#include<clang-c/Index.h>

#include "collector.h"

////////////////////
// Resolved path of a CXFile, g_free() it
char * cxfile_get_path(CXFile file) {

	CXString	cxpath = clang_File_tryGetRealPathName(file);
	const char	*path  = clang_getCString(cxpath);
	char		*resolved;
	int		cxpath_is_fallback = 0;		// [Claude] 0.9.0 perf

	if(path == NULL || !*path) {
		cxpath_is_fallback = 1;
		clang_disposeString(cxpath);
		cxpath = clang_getFileName(file);
		path = clang_getCString(cxpath);
	}

	// [Claude] 0.9.0 perf: tryGetRealPathName is the path clang resolved when it opened the file; realpath only
	// when it has none (the fallback name from clang_getFileName)
	char *real = path && cxpath_is_fallback ? realpath(path, NULL) : NULL;
	if(path && !cxpath_is_fallback) {
		resolved = g_strdup(path);
	}
	else if(real) {
		resolved = g_strdup(real);
		free(real);
	}
	else {
		resolved = g_strdup(path ? path : "");
	}

	clang_disposeString(cxpath);

	return resolved;
}

////////////////////
// Under the project root
int path_is_native(struct collector *coll, const char *path) {

	size_t root_len = strlen(coll->root);

	return !strncmp(path, coll->root, root_len) && (path[root_len] == '/' || coll->root[root_len - 1] == '/');
}

////////////////////
// Origin of a file:
//	native		under the project root
//	compiler	the compiler's own headers (lib/clang, lib/gcc)
//	system		clang treats it as a system header
//	extern		anything else
enum file_origin file_get_origin(struct collector *coll, CXFile file, const char *path) {		// [Claude] 0.9.0 5e not static: store/files.c

	if(path_is_native(coll, path))
		return FO_native;

	if(strstr(path, "/lib/clang/") || strstr(path, "/lib/gcc/"))
		return FO_compiler;

	if(file) {
		CXSourceLocation start = clang_getLocationForOffset(coll->tu, file, 0);

		if(clang_Location_isInSystemHeader(start))
			return FO_system;

	}

	return FO_extern;
}

// [Claude] 0.9.0 from preprocessor.c (in holding with the skipped ranges): the files a TU reads, for its currency
////////////////////
// Every file the TU reads, handed to the store layer for tu_files ([Claude] 0.9.0 5e tu_file_store)
static void visit_inclusion(CXFile included, CXSourceLocation *stack, unsigned int depth, CXClientData data) {

	struct collector *coll = data;

	tu_file_store(coll, included);		// [Claude] 0.9.0 5e store/files.c

	return;
}

////////////////////
int inclusions_collect(struct collector *coll) {

	clang_getInclusions(coll->tu, &visit_inclusion, coll);

	return 0;
}
