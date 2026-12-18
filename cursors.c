#include<glib.h>
#include<clang-c/Index.h>

#include "collector.h"

// [Claude] 0.9.0 5d libclang helpers shared by the collector's files: strings and a cursor's children (each was
// written twice before)
//
// cxstring_take
// cursor_get_children ── visit_child

////////////////////
// A CXString's text as a g_strdup'd copy ("" for none); the CXString is disposed. g_free() it
char * cxstring_take(CXString cxstr) {

	const char *text = clang_getCString(cxstr);
	char *copy = g_strdup(text ? text : "");

	clang_disposeString(cxstr);

	return copy;
}

////////////////////
// Every child, appended to the GArray of CXCursor in data
static enum CXChildVisitResult visit_child(CXCursor cursor, CXCursor parent, CXClientData data) {

	g_array_append_val((GArray *) data, cursor);

	return CXChildVisit_Continue;
}

////////////////////
// Direct children of a cursor, g_array_free() it
GArray * cursor_get_children(CXCursor cursor) {

	GArray *children = g_array_new(FALSE, FALSE, sizeof(CXCursor));

	clang_visitChildren(cursor, &visit_child, children);

	return children;
}
