#include<stdio.h>
#include<string.h>
#include<glib.h>
#include<clang-c/Index.h>

#include "sapling.h"

// [Claude] 0.9.0 step 6.2 Expression trees, Redwood's node kinds in GCC's operand order (db/sapling.sql, trees).
//
// An operator's dtype_id is its computed type. An implicit conversion (clang's ImplicitCastExpr, an unexposed
// expression around one operand with the operand's extent) is no node: on a reference it becomes the reference's
// dtype_id, outermost conversion first; on anything else the operator keeps its own type, and the conversion is
// the difference from what its parent takes. References keep their cursor; their rows come in step 6.3.
//
// add_expression ── expression
// add_expressions_within ── expression
// expression
// ├── implicit_child
// ├── first_token
// ├── whole_operand ── expansion_offset
// ├── type_or_none ── type_id
// ├── literal
// │   ├── string_bytes
// │   └── sql_literal
// ├── binary_kind
// ├── unary_kind
// ├── is_pointer
// ├── add_node
// └── build_statement (stmt_expr)

////////////////////
// derived_types id of a type, NONE when it has none or is unsupported
static long type_or_none(struct collector *coll, CXType t) {

	long id = (t.kind == CXType_Invalid) ? 0 : type_id(coll, t);

	return id > 0 ? id : NONE;
}

////////////////////
// Whether a type is a pointer once typedefs are resolved
static int is_pointer(CXType t) {

	return clang_getCanonicalType(t).kind == CXType_Pointer;
}

////////////////////
static enum CXChildVisitResult expr_children_visitor(CXCursor cursor, CXCursor parent, CXClientData data) {

	g_array_append_val((GArray *) data, cursor);

	return CXChildVisit_Continue;
}

////////////////////
// Direct children of a cursor that are expressions (type references and the like left out), g_array_free() it
static GArray * expr_children(CXCursor cursor) {

	GArray *all = g_array_new(FALSE, FALSE, sizeof(CXCursor));
	GArray *exprs = g_array_new(FALSE, FALSE, sizeof(CXCursor));

	clang_visitChildren(cursor, &expr_children_visitor, all);
	for(unsigned int i = 0; i < all->len; i++) {
		CXCursor child = g_array_index(all, CXCursor, i);

		if(clang_isExpression(clang_getCursorKind(child)))
			g_array_append_val(exprs, child);
	}
	g_array_free(all, TRUE);

	return exprs;
}

////////////////////
// The child of an implicit conversion: an unexposed expression with one expression child of the same extent.
// The null cursor for anything else
static CXCursor implicit_child(CXCursor cursor, GArray *children) {

	if(clang_getCursorKind(cursor) != CXCursor_UnexposedExpr || children->len != 1)
		return clang_getNullCursor();

	CXCursor child = g_array_index(children, CXCursor, 0);

	if(!clang_equalRanges(clang_getCursorExtent(cursor), clang_getCursorExtent(child)))
		return clang_getNullCursor();

	return child;
}

////////////////////
// The first token of a cursor's extent, g_free() it; NULL when it has none
static char * first_token(struct collector *coll, CXCursor cursor) {

	CXToken		*tokens;
	unsigned int	n_tokens;
	char		*spell = NULL;

	clang_tokenize(coll->tu, clang_getCursorExtent(cursor), &tokens, &n_tokens);
	if(n_tokens > 0) {
		CXString cxspell = clang_getTokenSpelling(coll->tu, tokens[0]);
		spell = g_strdup(clang_getCString(cxspell));
		clang_disposeString(cxspell);
	}
	clang_disposeTokens(coll->tu, tokens, n_tokens);

	return spell;
}

////////////////////
// File offset of a location after macro expansion
static unsigned int expansion_offset(CXSourceLocation location) {

	CXFile		file;
	unsigned int	line, col, offset;

	clang_getExpansionLocation(location, &file, &line, &col, &offset);

	return offset;
}

////////////////////
// Whether a type reference is the whole operand of sizeof(...) or alignof(...): nothing between its end and the
// closing parenthesis. libclang has no operand type, and its type reference names only the base of a derived one
// (sizeof(struct s *) references struct s), so only a lone name is taken
static int whole_operand(struct collector *coll, CXCursor op, CXCursor ref) {

	CXToken		*tokens;
	unsigned int	n_tokens;
	int		whole = 0;

	clang_tokenize(coll->tu, clang_getCursorExtent(op), &tokens, &n_tokens);
	if(n_tokens >= 2)
		whole = expansion_offset(clang_getRangeEnd(clang_getTokenExtent(coll->tu, tokens[n_tokens - 2]))) ==
			expansion_offset(clang_getRangeEnd(clang_getCursorExtent(ref)));
	clang_disposeTokens(coll->tu, tokens, n_tokens);

	return whole;
}

////////////////////
// Node kind of a binary or compound assignment operator, NONE for one C does not have
static long binary_kind(enum CXBinaryOperatorKind op) {

	switch(op) {
		case CXBinaryOperator_Mul:		return TK_mult;
		case CXBinaryOperator_Div:		return TK_div;
		case CXBinaryOperator_Rem:		return TK_mod;
		case CXBinaryOperator_Add:		return TK_add;
		case CXBinaryOperator_Sub:		return TK_sub;
		case CXBinaryOperator_Shl:		return TK_lshift;
		case CXBinaryOperator_Shr:		return TK_rshift;
		case CXBinaryOperator_LT:		return TK_lt;
		case CXBinaryOperator_GT:		return TK_gt;
		case CXBinaryOperator_LE:		return TK_le;
		case CXBinaryOperator_GE:		return TK_ge;
		case CXBinaryOperator_EQ:		return TK_eq;
		case CXBinaryOperator_NE:		return TK_ne;
		case CXBinaryOperator_And:		return TK_bit_and;
		case CXBinaryOperator_Xor:		return TK_bit_xor;
		case CXBinaryOperator_Or:		return TK_bit_or;
		case CXBinaryOperator_LAnd:		return TK_log_and;
		case CXBinaryOperator_LOr:		return TK_log_or;
		case CXBinaryOperator_Assign:		return TK_copy;
		case CXBinaryOperator_MulAssign:	return TK_mult | TK_COMPOUND;
		case CXBinaryOperator_DivAssign:	return TK_div | TK_COMPOUND;
		case CXBinaryOperator_RemAssign:	return TK_mod | TK_COMPOUND;
		case CXBinaryOperator_AddAssign:	return TK_add | TK_COMPOUND;
		case CXBinaryOperator_SubAssign:	return TK_sub | TK_COMPOUND;
		case CXBinaryOperator_ShlAssign:	return TK_lshift | TK_COMPOUND;
		case CXBinaryOperator_ShrAssign:	return TK_rshift | TK_COMPOUND;
		case CXBinaryOperator_AndAssign:	return TK_bit_and | TK_COMPOUND;
		case CXBinaryOperator_XorAssign:	return TK_bit_xor | TK_COMPOUND;
		case CXBinaryOperator_OrAssign:		return TK_bit_or | TK_COMPOUND;
		case CXBinaryOperator_Comma:		return TK_comma;
		default:				return NONE;
	}
}

////////////////////
// Node kind of a unary operator; NONE for __extension__, which is no node, and for one C does not have
static long unary_kind(enum CXUnaryOperatorKind op) {

	switch(op) {
		case CXUnaryOperator_PostInc:	return TK_inc;
		case CXUnaryOperator_PostDec:	return TK_inc | 1;
		case CXUnaryOperator_PreInc:	return TK_inc | 2;
		case CXUnaryOperator_PreDec:	return TK_inc | 3;
		case CXUnaryOperator_AddrOf:	return TK_addrof;
		case CXUnaryOperator_Deref:	return TK_deref;
		case CXUnaryOperator_Plus:	return TK_pos;
		case CXUnaryOperator_Minus:	return TK_neg;
		case CXUnaryOperator_Not:	return TK_bit_not;
		case CXUnaryOperator_LNot:	return TK_log_not;
		case CXUnaryOperator_Real:	return TK_cplx_real;
		case CXUnaryOperator_Imag:	return TK_cplx_imag;
		default:			return NONE;
	}
}

////////////////////
// The bytes of a narrow string literal from its spelling, which libclang gives concatenated and escaped ("x\ty\000z"),
// without the terminating NUL; g_free() it, its length in *len. NULL for a wide one (L, u, U prefix)
static char * string_bytes(const char *spell, int *len) {

	const char	*s = spell;
	GString		*out;

	if(!strncmp(s, "u8", 2))
		s += 2;
	if(*s != '"')
		return NULL;

	out = g_string_new(NULL);
	for(s++; *s && *s != '"'; s++) {
		if(*s != '\\') {
			g_string_append_c(out, *s);
			continue;
		}
		switch(*++s) {
			case 'n':	g_string_append_c(out, '\n');	break;
			case 't':	g_string_append_c(out, '\t');	break;
			case 'r':	g_string_append_c(out, '\r');	break;
			case 'a':	g_string_append_c(out, '\a');	break;
			case 'b':	g_string_append_c(out, '\b');	break;
			case 'f':	g_string_append_c(out, '\f');	break;
			case 'v':	g_string_append_c(out, '\v');	break;
			case 'e':	g_string_append_c(out, 033);	break;		// GNU
			case 'x': {
				unsigned int v = 0;
				while(g_ascii_isxdigit(s[1]))
					v = v * 16 + g_ascii_xdigit_value(*++s);
				g_string_append_c(out, (char) v);
				break;
			}
			case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7': {
				unsigned int v = *s - '0';
				for(int n = 1; n < 3 && s[1] >= '0' && s[1] <= '7'; n++)
					v = v * 8 + (*++s - '0');
				g_string_append_c(out, (char) v);
				break;
			}
			case '\0':
				s--;
				break;
			default:	g_string_append_c(out, *s);	break;		// \\ \" \' \?
		}
	}

	*len = (int) out->len;

	return g_string_free(out, FALSE);
}

////////////////////
// A literal's row: numeric_literals for integers and characters (a float's double bits as the integer);
// string_literals for a narrow string, raw_literals for one holding a NUL (its bytes) or a wide one (its spelling).
// NONE when it cannot be stored
static long literal(struct collector *coll, CXCursor cursor, enum CXCursorKind kind) {

	long		id = NONE;

	if(kind == CXCursor_StringLiteral) {
		CXString	cxspell = clang_getCursorSpelling(cursor);
		const char	*spell = clang_getCString(cxspell);
		int		len = 0;
		char		*bytes = string_bytes(spell, &len);

		if(bytes == NULL)
			id = sql_literal(coll, 2, 0, spell, (int) strlen(spell));
		else if(memchr(bytes, 0, len))
			id = sql_literal(coll, 2, 0, bytes, len);
		else
			id = sql_literal(coll, 1, 0, bytes, len);
		g_free(bytes);
		clang_disposeString(cxspell);

		return id;
	}

	CXEvalResult	result = clang_Cursor_Evaluate(cursor);
	CXEvalResultKind rkind = result ? clang_EvalResult_getKind(result) : CXEval_UnExposed;

	if(rkind == CXEval_Int) {
		long long v = clang_EvalResult_isUnsignedInt(result)
			? (long long) clang_EvalResult_getAsUnsigned(result) : clang_EvalResult_getAsLongLong(result);
		id = sql_literal(coll, 0, v, NULL, 0);
	}
	else if(rkind == CXEval_Float) {
		double		d = clang_EvalResult_getAsDouble(result);
		long long	v;

		memcpy(&v, &d, sizeof(v));
		id = sql_literal(coll, 0, v, NULL, 0);
	}

	if(result)
		clang_EvalResult_dispose(result);

	return id;
}

////////////////////
// Node for one expression and everything under it, at depth; conv is the type an implicit conversion around it
// gives it (CXType_Invalid for none). Returns the node index, NONE for nothing
static long expression(struct collector *coll, struct function_data *fd, CXCursor cursor, int depth, CXType conv) {

	enum CXCursorKind	kind = clang_getCursorKind(cursor);
	GArray			*children = expr_children(cursor);
	CXCursor		inner = implicit_child(cursor, children);
	long			idx = NONE;

#define NODE(n)		g_array_index(fd->nodes, struct node, (n))
#define CHILD(i)	g_array_index(children, CXCursor, (i))
#define NOCONV		((CXType) { .kind = CXType_Invalid })
// Adding nodes can move the array, so the child is built before the slot is addressed
#define SET_OP(slot, child)	do { long op_ = (child); NODE(idx).op[slot] = op_; } while(0)
#define SET_ROW(slot, row)	do { long row_ = (row); NODE(idx).op[slot] = row_; if(row_ != NONE) NODE(idx).raw |= 1 << (slot); } while(0)

	// an implicit conversion: no node, its type goes to a reference beneath (the outermost one)
	if(!clang_Cursor_isNull(inner)) {
		idx = expression(coll, fd, inner, depth, conv.kind != CXType_Invalid ? conv : clang_getCursorType(cursor));
		g_array_free(children, TRUE);
		return idx;
	}

	// __extension__ is no node either
	if(kind == CXCursor_UnaryOperator && clang_getCursorUnaryOperatorKind(cursor) == CXUnaryOperator_Extension &&
	   children->len == 1) {
		idx = expression(coll, fd, CHILD(0), depth, conv);
		g_array_free(children, TRUE);
		return idx;
	}

	CXType type = clang_getCursorType(cursor);

	switch(kind) {

		case CXCursor_DeclRefExpr: {
			CXCursor	ref = clang_getCursorReferenced(cursor);
			enum CXCursorKind rkind = clang_getCursorKind(ref);
			enum tree_kind	tk = rkind == CXCursor_ParmDecl ? TK_param_ref : rkind == CXCursor_FunctionDecl ? TK_func_ref
					   : rkind == CXCursor_EnumConstantDecl ? TK_const_ref : TK_var_ref;

			idx = add_node(fd, coll, tk, cursor, depth);
			if(conv.kind != CXType_Invalid)
				type = conv;
			break;
		}

		case CXCursor_IntegerLiteral:
		case CXCursor_FloatingLiteral:
		case CXCursor_CharacterLiteral:
		case CXCursor_StringLiteral:
			idx = add_node(fd, coll, kind == CXCursor_IntegerLiteral ? TK_int_lit : kind == CXCursor_FloatingLiteral ? TK_float_lit
					       : kind == CXCursor_CharacterLiteral ? TK_char_lit : TK_str_lit, cursor, depth);
			SET_ROW(0, literal(coll, cursor, kind));
			break;

		case CXCursor_ParenExpr:
			idx = add_node(fd, coll, TK_paren, cursor, depth);
			if(children->len > 0)
				SET_OP(0, expression(coll, fd, CHILD(0), depth + 1, NOCONV));
			break;

		case CXCursor_UnaryOperator: {
			long tk = unary_kind(clang_getCursorUnaryOperatorKind(cursor));

			if(tk == NONE)
				goto unexposed;
			if((tk & ~3) == TK_inc && is_pointer(type))
				tk |= 4;
			// ~ on a complex value is the conjugate
			if(tk == TK_bit_not && clang_getCanonicalType(type).kind == CXType_Complex)
				tk = TK_conjugate;
			idx = add_node(fd, coll, tk, cursor, depth);
			if(children->len > 0)
				SET_OP(0, expression(coll, fd, CHILD(0), depth + 1, NOCONV));
			break;
		}

		case CXCursor_BinaryOperator:
		case CXCursor_CompoundAssignOperator: {
			long tk = binary_kind(clang_getCursorBinaryOperatorKind(cursor));

			if(tk == NONE || children->len < 2)
				goto unexposed;

			// pointer arithmetic: a pointer result marks it, pointer minus pointer is diff_ptr
			int base = tk & ~TK_COMPOUND;
			if(base == TK_add || base == TK_sub) {
				int lp = is_pointer(clang_getCursorType(CHILD(0)));
				int rp = is_pointer(clang_getCursorType(CHILD(1)));

				if(tk == TK_sub && lp && rp)
					tk = TK_diff_ptr;
				else if(lp || rp)
					tk |= TK_POINTER;
			}
			idx = add_node(fd, coll, tk, cursor, depth);
			SET_OP(0, expression(coll, fd, CHILD(0), depth + 1, NOCONV));
			SET_OP(1, expression(coll, fd, CHILD(1), depth + 1, NOCONV));
			break;
		}

		case CXCursor_ConditionalOperator:
			idx = add_node(fd, coll, TK_cond, cursor, depth);
			for(unsigned int i = 0; i < children->len && i < 3; i++)
				SET_OP(i, expression(coll, fd, CHILD(i), depth + 1, NOCONV));
			break;

		case CXCursor_ArraySubscriptExpr: {
			// the array or pointer first, whichever side it is written on (i[p])
			int swap = children->len == 2 && !is_pointer(clang_getCursorType(CHILD(0))) &&
				   is_pointer(clang_getCursorType(CHILD(1)));

			idx = add_node(fd, coll, TK_subscript, cursor, depth);
			if(children->len == 2) {
				SET_OP(0, expression(coll, fd, CHILD(swap ? 1 : 0), depth + 1, NOCONV));
				SET_OP(1, expression(coll, fd, CHILD(swap ? 0 : 1), depth + 1, NOCONV));
			}
			break;
		}

		case CXCursor_MemberRefExpr:
			// op_b, the field, comes in step 6.3
			idx = add_node(fd, coll, children->len > 0 && is_pointer(clang_getCursorType(CHILD(0))) ? TK_member_ptr : TK_member,
				       cursor, depth);
			if(children->len > 0)
				SET_OP(0, expression(coll, fd, CHILD(0), depth + 1, NOCONV));
			break;

		case CXCursor_CallExpr: {
			struct call_site call = { .node = NONE, .block = NONE };

			idx = add_node(fd, coll, TK_call, cursor, depth);
			call.node = idx;
			g_array_append_val(fd->calls, call);
			if(children->len > 0)
				SET_OP(0, expression(coll, fd, CHILD(0), depth + 1, NOCONV));
			for(unsigned int i = 1; i < children->len; i++)
				expression(coll, fd, CHILD(i), depth + 1, NOCONV);
			break;
		}

		case CXCursor_CStyleCastExpr:
			idx = add_node(fd, coll, TK_cast, cursor, depth);
			if(children->len > 0)
				SET_OP(0, expression(coll, fd, CHILD(children->len - 1), depth + 1, NOCONV));
			SET_ROW(1, type_or_none(coll, type));
			break;

		case CXCursor_CompoundLiteralExpr:
			idx = add_node(fd, coll, TK_compound_lit, cursor, depth);
			if(children->len > 0)
				SET_OP(0, expression(coll, fd, CHILD(children->len - 1), depth + 1, NOCONV));
			break;

		case CXCursor_InitListExpr:
			idx = add_node(fd, coll, TK_construct, cursor, depth);
			for(unsigned int i = 0; i < children->len; i++)
				expression(coll, fd, CHILD(i), depth + 1, NOCONV);
			break;

		case CXCursor_UnaryExpr: {
			// sizeof, _Alignof, __alignof__: of an expression, or of a type libclang names by a type reference
			char	*tok = first_token(coll, cursor);
			int	align = tok && strstr(tok, "lignof") != NULL;

			// of an expression when the expression runs to its end; an array size in a type operand
			// (sizeof(S[3])) does not
			int of_expr = children->len > 0 &&
				      expansion_offset(clang_getRangeEnd(clang_getCursorExtent(CHILD(0)))) ==
				      expansion_offset(clang_getRangeEnd(clang_getCursorExtent(cursor)));

			g_free(tok);
			if(of_expr && !align) {
				idx = add_node(fd, coll, TK_sizeof_expr, cursor, depth);
				SET_OP(0, expression(coll, fd, CHILD(0), depth + 1, NOCONV));
			}
			else {
				idx = add_node(fd, coll, align ? TK_alignof : TK_sizeof_type, cursor, depth);
				CXCursor ref = clang_getNullCursor();
				GArray *all = g_array_new(FALSE, FALSE, sizeof(CXCursor));
				clang_visitChildren(cursor, &expr_children_visitor, all);
				for(unsigned int i = 0; i < all->len; i++)
					if(clang_getCursorKind(g_array_index(all, CXCursor, i)) == CXCursor_TypeRef)
						ref = g_array_index(all, CXCursor, i);
				g_array_free(all, TRUE);
				if(!clang_Cursor_isNull(ref) && whole_operand(coll, cursor, ref))
					SET_ROW(0, type_or_none(coll, clang_getCursorType(ref)));
				else if(of_expr)
					SET_OP(0, expression(coll, fd, CHILD(0), depth + 1, NOCONV));	// __alignof__ expr
			}
			break;
		}

		case CXCursor_AddrLabelExpr:
			idx = add_node(fd, coll, TK_label_addr, cursor, depth);
			g_array_append_val(fd->gotos, idx);		// op_a, its label node, resolved with the gotos
			break;

		case CXCursor_StmtExpr: {
			GArray *all = g_array_new(FALSE, FALSE, sizeof(CXCursor));

			idx = add_node(fd, coll, TK_stmt_expr, cursor, depth);
			clang_visitChildren(cursor, &expr_children_visitor, all);
			for(unsigned int i = 0; i < all->len; i++)
				if(clang_getCursorKind(g_array_index(all, CXCursor, i)) == CXCursor_CompoundStmt)
					build_statement(coll, fd, g_array_index(all, CXCursor, i), depth + 1);
			g_array_free(all, TRUE);
			break;
		}

		case CXCursor_GenericSelectionExpr:
			idx = add_node(fd, coll, TK_generic, cursor, depth);
			for(unsigned int i = 0; i < children->len; i++)
				expression(coll, fd, CHILD(i), depth + 1, NOCONV);
			break;

		case CXCursor_UnexposedExpr: {
			// __builtin_va_arg(ap, type)
			char *tok = first_token(coll, cursor);
			int va = tok && !strcmp(tok, "__builtin_va_arg");

			g_free(tok);
			if(va) {
				idx = add_node(fd, coll, TK_va_arg, cursor, depth);
				if(children->len > 0)
					SET_OP(0, expression(coll, fd, CHILD(0), depth + 1, NOCONV));
				SET_ROW(1, type_or_none(coll, type));
				break;
			}
			// a lone operand under it: nothing of its own to record
			if(children->len == 1) {
				idx = expression(coll, fd, CHILD(0), depth, conv);
				g_array_free(children, TRUE);
				return idx;
			}
			goto unexposed;
		}

		default:
		unexposed:
			// what libclang does not expose: a noop holding its operands
			idx = add_node(fd, coll, TK_noop, cursor, depth);
			for(unsigned int i = 0; i < children->len; i++)
				expression(coll, fd, CHILD(i), depth + 1, NOCONV);
			break;
	}

	NODE(idx).dtype = type_or_none(coll, type);
	NODE(idx).bound_right = fd->nodes->len - 1;

#undef SET_ROW
#undef SET_OP
#undef NOCONV
#undef CHILD
#undef NODE

	g_array_free(children, TRUE);

	return idx;
}

////////////////////
// Node for an expression cursor and everything under it; returns the node index
long add_expression(struct collector *coll, struct function_data *fd, CXCursor cursor, int depth) {

	return expression(coll, fd, cursor, depth, (CXType) { .kind = CXType_Invalid });
}

////////////////////
// The expressions directly under a cursor (a statement libclang does not expose, an asm's operands), each a node at
// depth, by containment
void add_expressions_within(struct collector *coll, struct function_data *fd, CXCursor cursor, int depth) {

	GArray *children = expr_children(cursor);

	for(unsigned int i = 0; i < children->len; i++)
		add_expression(coll, fd, g_array_index(children, CXCursor, i), depth);
	g_array_free(children, TRUE);

	return;
}
