// [Claude] this whole file
//
// Semantic relation graph: every reference to a variable, parameter, field or function in a function's
// expressions is an occurrence; two occurrences of one expression are joined by an edge whose kind is the
// operator where their paths in the expression meet (no temporaries are stored):
//
//	=				copy; comparison when either side is a ?: condition, else return when either
//					side is a call's result, else reference when either side went through & or *
//	op=  + - * / % << >> & | ^	operation
//	< > <= >= == != && ||		comparison
//	c ? a : b			no edges among c, a and b (second order); all pass up, c's occurrences
//					marked as the condition: what the result goes to is selected by c, copied from
//					a or b
//	[]				subscript: the array side with the index side; only the array side passes up
//	. ->				member: the base with the field; only the field passes up
//	call				argument: the callee with each argument's occurrences, with the argument's
//					position (from 1); only the callee passes up, marked as the call's result;
//					arguments are not related to each other
//	& *				mark the occurrences passing through them
//	return x			return: x's occurrences with the function's own name
//
// Anything else (, casts, parens, other unary operators, GNU's two-operand ?:) passes its operands' occurrences up with no
// edges between them. Every declaration of a variable or parameter is an occurrence at its name, a variable's
// related to its initializer as by =; a function definition's name is one too. Nothing passes out of a statement.
//
// File-scope variable declarations (build_file_scope_srg) are walked the same way, each on its own.
//
// An occurrence sits at its file location: where it is written, for a reference passed to a macro as an
// argument; at the expansion site, for one in the macro's body.

#include<stdio.h>
#include<glib.h>
#include<clang-c/Index.h>

#include "sapling.h"

////////////////////
// An occurrence passed up an expression: its index in function_data.occurrences and how it got there
struct srg_ref {
	long		occ;
	unsigned int	flags;
};

#define REF_POINTER	(1 << 0)	// went through & or *
#define REF_RESULT	(1 << 1)	// stands for a call's result
#define REF_CONDITION	(1 << 2)	// in the condition of a ?:

static GArray *	srg_walk(struct collector *, struct function_data *, CXCursor);

////////////////////
// Scope of a declaration, from its kind, linkage and storage class; a parameter's position, from 1, into *pos
static enum symbol_scope decl_scope(CXCursor decl, int *pos) {

	*pos = 0;

	switch(clang_getCursorKind(decl)) {
		case CXCursor_FieldDecl:
			return SC_field;

		case CXCursor_ParmDecl: {
			CXCursor function = clang_getCursorSemanticParent(decl);
			int	 n_args = clang_Cursor_getNumArguments(function);

			for(int i = 0; i < n_args; i++)
				if(clang_equalCursors(clang_Cursor_getArgument(function, i), decl))
					*pos = i + 1;
			return SC_parameter;
		}

		case CXCursor_FunctionDecl:
		case CXCursor_VarDecl:
			switch(clang_getCursorLinkage(decl)) {
				case CXLinkage_External:
				case CXLinkage_UniqueExternal:	return SC_global;
				case CXLinkage_Internal:	return SC_file;
				case CXLinkage_NoLinkage:
					return clang_Cursor_getStorageClass(decl) == CX_SC_Static ? SC_local_static : SC_local;
				default:			return SC_unknown;
			}

		default:
			return SC_unknown;
	}
}

////////////////////
// Occurrence of a referenced declaration at a cursor's location; NONE when the declaration is not a variable,
// parameter, field or function, or has no USR
static long add_occurrence(struct collector *coll, struct function_data *fd, CXCursor cursor, CXCursor decl) {

	enum symbol_kind	kind = callee_kind(decl);
	long			idx = NONE;

	if(kind == SK_other)
		return NONE;

	type_of_decl(coll, decl);		// 0.9.0: its type, stored for now, linked later

	CXString	cxusr = clang_getCursorUSR(decl);
	const char	*usr = clang_getCString(cxusr);

	if(usr && *usr) {
		struct occurrence	occ = { .kind = kind };
		CXString		cxname = clang_getCursorSpelling(decl);
		CXFile			file;
		unsigned int		offset;

		occ.scope = decl_scope(decl, &occ.param_pos);

		// where a macro argument is written, else the expansion site (was clang_getExpansionLocation)
		clang_getFileLocation(clang_getCursorLocation(cursor), &file, &occ.line, &occ.col, &offset);
		occ.file_id = file_id_for(coll, file);
		occ.usr	    = g_strdup(usr);
		occ.name    = g_strdup(clang_getCString(cxname));
		clang_disposeString(cxname);

		g_array_append_val(fd->occurrences, occ);
		idx = fd->occurrences->len - 1;
	}
	clang_disposeString(cxusr);

	return idx;
}

////////////////////
static void append_ref(GArray *refs, long occ, unsigned int flags) {

	struct srg_ref ref = { .occ = occ, .flags = flags };

	if(occ != NONE)
		g_array_append_val(refs, ref);

	return;
}

////////////////////
// Move the refs of from into to, freeing from
static void take_refs(GArray *to, GArray *from) {

	g_array_append_vals(to, from->data, from->len);
	g_array_free(from, TRUE);

	return;
}

////////////////////
// An edge between every occurrence of a and every occurrence of b; a copy becomes return or reference by the
// marks the occurrences carry
static void relate(struct function_data *fd, GArray *a, GArray *b, enum sem_rel kind) {

	for(unsigned int i = 0; i < a->len; i++) {
		struct srg_ref *ra = &g_array_index(a, struct srg_ref, i);

		for(unsigned int j = 0; j < b->len; j++) {
			struct srg_ref	*rb = &g_array_index(b, struct srg_ref, j);
			unsigned int	marks = ra->flags | rb->flags;
			struct srg_edge	edge = { .a = ra->occ, .b = rb->occ, .kind = kind, .arg_pos = 0 };

			if(ra->occ == rb->occ)
				continue;

			if(kind == SR_copy && (marks & REF_CONDITION))
				edge.kind = SR_comparison;
			else if(kind == SR_copy && (marks & REF_RESULT))
				edge.kind = SR_return;
			else if(kind == SR_copy && (marks & REF_POINTER))
				edge.kind = SR_reference;

			g_array_append_val(fd->srg_edges, edge);
		}
	}

	return;
}

////////////////////
// Relation kind of a binary or compound assignment operator; -1 for operators that relate nothing
static int binary_relation(enum CXBinaryOperatorKind op) {

	switch(op) {
		case CXBinaryOperator_Assign:		return SR_copy;

		case CXBinaryOperator_Mul:
		case CXBinaryOperator_Div:
		case CXBinaryOperator_Rem:
		case CXBinaryOperator_Add:
		case CXBinaryOperator_Sub:
		case CXBinaryOperator_Shl:
		case CXBinaryOperator_Shr:
		case CXBinaryOperator_And:
		case CXBinaryOperator_Xor:
		case CXBinaryOperator_Or:
		case CXBinaryOperator_MulAssign:
		case CXBinaryOperator_DivAssign:
		case CXBinaryOperator_RemAssign:
		case CXBinaryOperator_AddAssign:
		case CXBinaryOperator_SubAssign:
		case CXBinaryOperator_ShlAssign:
		case CXBinaryOperator_ShrAssign:
		case CXBinaryOperator_AndAssign:
		case CXBinaryOperator_XorAssign:
		case CXBinaryOperator_OrAssign:		return SR_operation;

		case CXBinaryOperator_LT:
		case CXBinaryOperator_GT:
		case CXBinaryOperator_LE:
		case CXBinaryOperator_GE:
		case CXBinaryOperator_EQ:
		case CXBinaryOperator_NE:
		case CXBinaryOperator_LAnd:
		case CXBinaryOperator_LOr:		return SR_comparison;

		default:				return -1;
	}
}

////////////////////
// Two-operand expression: the first child's occurrences related to the second's by kind (-1: none); both
// pass up. A cursor without exactly two children passes its children's occurrences up unrelated
static void srg_binary(struct collector *coll, struct function_data *fd, CXCursor cursor, int kind, GArray *refs) {

	GArray *children = cursor_children(cursor);

	if(children->len == 2) {
		GArray *lhs = srg_walk(coll, fd, g_array_index(children, CXCursor, 0));
		GArray *rhs = srg_walk(coll, fd, g_array_index(children, CXCursor, 1));

		if(kind >= 0)
			relate(fd, lhs, rhs, kind);

		take_refs(refs, lhs);
		take_refs(refs, rhs);
	}
	else {
		for(unsigned int i = 0; i < children->len; i++)
			take_refs(refs, srg_walk(coll, fd, g_array_index(children, CXCursor, i)));
	}
	g_array_free(children, TRUE);

	return;
}

////////////////////
// Call: callee (first child) related to each argument (the rest) as argument; the callee's occurrences pass
// up as the call's result, the arguments' don't
static void srg_call(struct collector *coll, struct function_data *fd, CXCursor cursor, GArray *refs) {

	GArray *children = cursor_children(cursor);

	if(children->len) {
		GArray *callee = srg_walk(coll, fd, g_array_index(children, CXCursor, 0));

		for(unsigned int i = 1; i < children->len; i++) {
			GArray		*arg = srg_walk(coll, fd, g_array_index(children, CXCursor, i));
			unsigned int	first = fd->srg_edges->len;

			relate(fd, callee, arg, SR_argument);
			g_array_free(arg, TRUE);

			// the edges just added are this argument's: child i is argument i, from 1
			for(unsigned int j = first; j < fd->srg_edges->len; j++)
				g_array_index(fd->srg_edges, struct srg_edge, j).arg_pos = i;
		}

		for(unsigned int i = 0; i < callee->len; i++)
			g_array_index(callee, struct srg_ref, i).flags |= REF_RESULT;
		take_refs(refs, callee);
	}
	g_array_free(children, TRUE);

	return;
}

////////////////////
// Occurrences a cursor passes up to its parent expression; edges are added on the way
// Returns a new array of struct srg_ref, g_array_free() it
static GArray * srg_walk(struct collector *coll, struct function_data *fd, CXCursor cursor) {

	GArray			*refs = g_array_new(FALSE, FALSE, sizeof(struct srg_ref));
	GArray			*children;
	enum CXCursorKind	kind = clang_getCursorKind(cursor);

	// return x: x's occurrences with the function's own name; nothing passes out of it
	if(kind == CXCursor_ReturnStmt) {
		GArray *self = g_array_new(FALSE, FALSE, sizeof(struct srg_ref));

		append_ref(self, fd->self_occ, 0);
		children = cursor_children(cursor);
		for(unsigned int i = 0; i < children->len; i++) {
			GArray *value = srg_walk(coll, fd, g_array_index(children, CXCursor, i));
			relate(fd, value, self, SR_return);
			g_array_free(value, TRUE);
		}
		g_array_free(children, TRUE);
		g_array_free(self, TRUE);

		return refs;
	}

	// a statement ends its expressions: walked for their edges, nothing passes out of it
	if(clang_isStatement(kind)) {
		children = cursor_children(cursor);
		for(unsigned int i = 0; i < children->len; i++)
			g_array_free(srg_walk(coll, fd, g_array_index(children, CXCursor, i)), TRUE);
		g_array_free(children, TRUE);

		return refs;
	}

	switch(kind) {
		case CXCursor_DeclRefExpr:
			append_ref(refs, add_occurrence(coll, fd, cursor, clang_getCursorReferenced(cursor)), 0);
			break;

		// base . field: the base's occurrences (its only child) with the field's, at the field name; only the
		// field passes up
		case CXCursor_MemberRefExpr: {
			GArray *base = g_array_new(FALSE, FALSE, sizeof(struct srg_ref));

			children = cursor_children(cursor);
			for(unsigned int i = 0; i < children->len; i++)
				take_refs(base, srg_walk(coll, fd, g_array_index(children, CXCursor, i)));
			g_array_free(children, TRUE);

			append_ref(refs, add_occurrence(coll, fd, cursor, clang_getCursorReferenced(cursor)), 0);
			relate(fd, base, refs, SR_member);
			g_array_free(base, TRUE);
			break;
		}

		// array [ index ]: related as subscript; only the array side (the first child) passes up
		case CXCursor_ArraySubscriptExpr:
			children = cursor_children(cursor);
			if(children->len == 2) {
				GArray *index = srg_walk(coll, fd, g_array_index(children, CXCursor, 1));

				take_refs(refs, srg_walk(coll, fd, g_array_index(children, CXCursor, 0)));
				relate(fd, refs, index, SR_subscript);
				g_array_free(index, TRUE);
			}
			g_array_free(children, TRUE);
			break;

		case CXCursor_BinaryOperator:
		case CXCursor_CompoundAssignOperator:
			srg_binary(coll, fd, cursor, binary_relation(clang_getCursorBinaryOperatorKind(cursor)), refs);
			break;

		case CXCursor_UnaryOperator: {
			enum CXUnaryOperatorKind op = clang_getCursorUnaryOperatorKind(cursor);

			children = cursor_children(cursor);
			for(unsigned int i = 0; i < children->len; i++)
				take_refs(refs, srg_walk(coll, fd, g_array_index(children, CXCursor, i)));
			g_array_free(children, TRUE);

			if(op == CXUnaryOperator_AddrOf || op == CXUnaryOperator_Deref)
				for(unsigned int i = 0; i < refs->len; i++)
					g_array_index(refs, struct srg_ref, i).flags |= REF_POINTER;
			break;
		}

		case CXCursor_CallExpr:
			srg_call(coll, fd, cursor, refs);
			break;

		// c ? a : b: nothing related inside it; the condition's occurrences pass up marked
		case CXCursor_ConditionalOperator:
			children = cursor_children(cursor);
			for(unsigned int i = 0; i < children->len; i++) {
				GArray *part = srg_walk(coll, fd, g_array_index(children, CXCursor, i));

				if(i == 0 && children->len == 3)
					for(unsigned int j = 0; j < part->len; j++)
						g_array_index(part, struct srg_ref, j).flags |= REF_CONDITION;
				take_refs(refs, part);
			}
			g_array_free(children, TRUE);
			break;

		// the variable at its name, with any initializer as by =; nothing passes out of a declaration
		case CXCursor_VarDecl: {
			CXCursor	init = clang_Cursor_getVarDeclInitializer(cursor);
			GArray		*var = g_array_new(FALSE, FALSE, sizeof(struct srg_ref));

			append_ref(var, add_occurrence(coll, fd, cursor, cursor), 0);
			if(!clang_Cursor_isNull(init)) {
				GArray *vals = srg_walk(coll, fd, init);

				relate(fd, var, vals, SR_copy);
				g_array_free(vals, TRUE);
			}
			g_array_free(var, TRUE);
			break;
		}

		// a parameter at its name
		case CXCursor_ParmDecl:
			add_occurrence(coll, fd, cursor, cursor);
			break;

		default:
			children = cursor_children(cursor);
			for(unsigned int i = 0; i < children->len; i++)
				take_refs(refs, srg_walk(coll, fd, g_array_index(children, CXCursor, i)));
			g_array_free(children, TRUE);
	}

	return refs;
}

////////////////////
// Occurrences and SRG edges of a function definition, into fd->occurrences and fd->srg_edges; its own name
// first, for its return edges
void build_function_srg(struct collector *coll, struct function_data *fd) {

	fd->self_occ = add_occurrence(coll, fd, fd->cursor, fd->cursor);
	g_array_free(srg_walk(coll, fd, fd->cursor), TRUE);

	return;
}

////////////////////
// Occurrences and SRG edges of one file-scope variable declaration, inserted at once: there is no function to
// carry them. A header's declaration is walked by every TU that includes it; the inserts keep one copy
// Returns the number of errors
int build_file_scope_srg(struct collector *coll, CXCursor cursor) {

	struct function_data	fd = {
		.occurrences	= g_array_new(FALSE, FALSE, sizeof(struct occurrence)),
		.srg_edges	= g_array_new(FALSE, FALSE, sizeof(struct srg_edge)),
		.self_occ	= NONE
	};
	int			errors;

	g_array_free(srg_walk(coll, &fd, cursor), TRUE);
	errors = sql_insert_srg(coll, fd.occurrences, fd.srg_edges);

	for(unsigned int i = 0; i < fd.occurrences->len; i++) {
		struct occurrence *occ = &g_array_index(fd.occurrences, struct occurrence, i);
		g_free(occ->usr);
		g_free(occ->name);
	}
	g_array_free(fd.occurrences, TRUE);
	g_array_free(fd.srg_edges, TRUE);

	return errors;
}
