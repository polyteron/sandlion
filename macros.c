#include<clang-c/Index.h>

#include "collector.h"

// [Claude] 0.9.0 5d Macro expansion (the review notes: under macros). Macro collection itself is in holding
// (holding/macros.cpp).
//
// macro_get_expansion_offset

////////////////////
// File offset of a location after macro expansion: token positions compared in the expanded text
unsigned int macro_get_expansion_offset(CXSourceLocation location) {

	CXFile		file;
	unsigned int	line, col, offset;

	clang_getExpansionLocation(location, &file, &line, &col, &offset);

	return offset;
}
