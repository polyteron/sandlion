#include<string.h>
#include<glib.h>
#include<clang-c/Index.h>

#include "collector.h"

// [Claude] 0.9.0 5d libclang helpers shared by the collector's files: strings and a cursor's children (each was
// written twice before)
//
// cxstring_take
// cursor_get_children ── visit_child
// cursor_has_attribute ── cursor_get_attribute_text, attribute_find ── attribute_list_find [Claude] 0.9.0 6
// cursor_get_attribute_argument ── cursor_get_attribute_text, attribute_find ── attribute_list_find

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

// [Claude] 0.9.0 6 GNU attributes libclang does not expose (used, retain, cleanup, constructor, destructor: it gives
// them as unexposed attributes, without their names or arguments) are read from the declaration as clang prints it,
// without a body: its __attribute__((...)) lists. Names are compared as written, so each list of names has the
// plain and the __name__ spelling

// the attribute names that make the compiler emit an unreferenced definition
const char *const emit_attributes[]		= { "used", "__used__", "retain", "__retain__", NULL };
const char *const cleanup_attributes[]		= { "cleanup", "__cleanup__", NULL };
const char *const constructor_attributes[]	= { "constructor", "__constructor__", NULL };
const char *const destructor_attributes[]	= { "destructor", "__destructor__", NULL };

////////////////////
// [Claude] 0.9.0 6 A declaration's printed text without a body, NULL when it has no attributes. g_free() it
static char * cursor_get_attribute_text(CXCursor cursor) {

	if(!clang_Cursor_hasAttrs(cursor))
		return NULL;

	CXPrintingPolicy policy = clang_getCursorPrintingPolicy(cursor);

	clang_PrintingPolicy_setProperty(policy, CXPrintingPolicy_TerseOutput, 1);

	char *text = cxstring_take(clang_getCursorPrettyPrinted(cursor, policy));

	clang_PrintingPolicy_dispose(policy);

	return text;
}

////////////////////
// [Claude] 0.9.0 6 In one attribute list (list, the text between __attribute__(( and )), split at the commas), the
// first attribute named one of names: its argument (the text in its parentheses, stripped; "" for none) as a
// g_strdup'd copy, NULL when none is
static char * attribute_list_find(const char *list, const char *const *names) {

	char	**items = g_strsplit(list, ",", -1);
	char	*found = NULL;

	for(int i = 0; items[i] && !found; i++) {
		char *name = items[i];
		char *args = strchr(name, '(');
		char *end;

		if(args)
			*args++ = '\0';

		g_strstrip(name);
		for(int j = 0; names[j] && !found; j++) {
			if(strcmp(name, names[j]) != 0)
				continue;

			end = args ? strrchr(args, ')') : NULL;
			if(end)
				*end = '\0';

			if(args)
				g_strstrip(args);

			found = g_strdup(args ? args : "");
		}
	}
	g_strfreev(items);

	return found;
}

////////////////////
// [Claude] 0.9.0 6 In a declaration's printed text, the first attribute named one of names, from any of its
// __attribute__((...)) lists: its argument as attribute_list_find gives it, NULL when none is
static char * attribute_find(const char *text, const char *const *names) {

	const char	*at = strstr(text, "__attribute__((");
	char		*found = NULL;

	while(at != NULL && found == NULL) {
		const char	*list = at + strlen("__attribute__((");
		const char	*end = strstr(list, "))");
		char		*copy = end ? g_strndup(list, end - list) : g_strdup(list);

		found = attribute_list_find(copy, names);
		g_free(copy);
		at = strstr(list, "__attribute__((");
	}

	return found;
}

////////////////////
// [Claude] 0.9.0 6 Whether a declaration carries an attribute named one of names
int cursor_has_attribute(CXCursor cursor, const char *const *names) {

	char	*text = cursor_get_attribute_text(cursor);
	char	*found = text ? attribute_find(text, names) : NULL;
	int	has = found != NULL;

	g_free(found);
	g_free(text);

	return has;
}

////////////////////
// [Claude] 0.9.0 6 The argument of a declaration's attribute named one of names (cleanup(freep): "freep"), NULL when
// it has none. g_free() it
char * cursor_get_attribute_argument(CXCursor cursor, const char *const *names) {

	char *text = cursor_get_attribute_text(cursor);
	char *found = text ? attribute_find(text, names) : NULL;

	g_free(text);

	return found;
}
