#include<stdio.h>
#include<string.h>
#include<glib.h>
#include<clang-c/Index.h>

#include "collector.h"

// [Claude] 0.9.0 step 6.2 Expression trees, Redwood's node kinds in GCC's operand order (db/sandlion.sql, trees).
//
// An operator's dtype_id is its computed type. An implicit conversion (clang's ImplicitCastExpr, an unexposed
// expression around one operand with the operand's extent) is no node: on a reference it becomes the reference's
// dtype_id, outermost conversion first; on anything else the operator keeps its own type, and the conversion is
// the difference from what its parent takes. References keep their cursor; their rows come in step 6.3.
//
// expr_add ── expr_add_converted
// expr_add_children ── expr_children, expr_add
// expr_add_converted
// ├── expr_children
// ├── implicit_conversion_get_child
// ├── expr_add_reference, expr_add_literal, expr_add_paren, expr_add_unary, expr_add_binary,
// │   expr_add_conditional, expr_add_subscript, expr_add_member, expr_add_call, expr_add_cast,
// │   expr_add_compound_literal, expr_add_construct, expr_add_sizeof, expr_add_label_addr, expr_add_stmt_expr,
// │   expr_add_generic, expr_add_va_arg, expr_add_noop
// │   ├── expr_add_node ── tree_add_node
// │   ├── expr_add_child ── expr_add_converted
// │   ├── expr_set_op, expr_set_row
// │   ├── string_literal_resolve ── string_literal_decode, literal_store (literal)
// │   ├── literal_get_value (literal)
// │   ├── cursor_get_first_token (sizeof, va_arg)
// │   ├── type_ref_is_whole_operand ── macro_get_expansion_offset (sizeof)
// │   ├── cxtype_get_dtype_or_none ── get_dtype_from_cxtype
// │   ├── cxtype_is_pointer
// │   └── stmt_add (stmt_expr)
// └── expr_is_va_arg ── cursor_get_first_token (unexposed)

////////////////////
// derived_types id of a type, NONE when it has none or is unsupported
static long cxtype_get_dtype_or_none(struct collector *coll, CXType type) {

	long id = (type.kind == CXType_Invalid) ? 0 : get_dtype_from_cxtype(coll, type);

	return id > 0 ? id : NONE;
}

////////////////////
// Whether a type is a pointer once typedefs are resolved
static int cxtype_is_pointer(CXType type) {

	return clang_getCanonicalType(type).kind == CXType_Pointer;
}

////////////////////
// Direct children of a cursor that are expressions (type references and the like left out), g_array_free() it
static GArray * expr_children(CXCursor cursor) {

	GArray *all = cursor_get_children(cursor);
	GArray *exprs = g_array_new(FALSE, FALSE, sizeof(CXCursor));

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
static CXCursor implicit_conversion_get_child(CXCursor cursor, GArray *children) {

	if(clang_getCursorKind(cursor) != CXCursor_UnexposedExpr || children->len != 1)
		return clang_getNullCursor();

	CXCursor child = g_array_index(children, CXCursor, 0);

	if(!clang_equalRanges(clang_getCursorExtent(cursor), clang_getCursorExtent(child)))
		return clang_getNullCursor();

	return child;
}

////////////////////
// The first token of a cursor's extent, g_free() it; NULL when it has none
static char * cursor_get_first_token(struct collector *coll, CXCursor cursor) {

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
// Whether a type reference is the whole operand of sizeof(...) or alignof(...): nothing between its end and the
// closing parenthesis. libclang has no operand type, and its type reference names only the base of a derived one
// (sizeof(struct s *) references struct s), so only a lone name is taken
static int type_ref_is_whole_operand(struct collector *coll, CXCursor op, CXCursor ref) {

	CXToken		*tokens;
	unsigned int	n_tokens;
	int		whole = 0;

	clang_tokenize(coll->tu, clang_getCursorExtent(op), &tokens, &n_tokens);
	if(n_tokens >= 2)
		whole = macro_get_expansion_offset(clang_getRangeEnd(clang_getTokenExtent(coll->tu, tokens[n_tokens - 2]))) ==
			macro_get_expansion_offset(clang_getRangeEnd(clang_getCursorExtent(ref)));

	clang_disposeTokens(coll->tu, tokens, n_tokens);

	return whole;
}

////////////////////
// [Claude] 0.9.0 5b node kinds of binary and compound assignment operators, by clang operator kind; 0 for one C does
// not have (no binary operator is a noop node)
static const long binary_tree_kinds[CXBinaryOperator_Last + 1] = {
	[CXBinaryOperator_Mul]		= TK_mult,
	[CXBinaryOperator_Div]		= TK_div,
	[CXBinaryOperator_Rem]		= TK_mod,
	[CXBinaryOperator_Add]		= TK_add,
	[CXBinaryOperator_Sub]		= TK_sub,
	[CXBinaryOperator_Shl]		= TK_lshift,
	[CXBinaryOperator_Shr]		= TK_rshift,
	[CXBinaryOperator_LT]		= TK_lt,
	[CXBinaryOperator_GT]		= TK_gt,
	[CXBinaryOperator_LE]		= TK_le,
	[CXBinaryOperator_GE]		= TK_ge,
	[CXBinaryOperator_EQ]		= TK_eq,
	[CXBinaryOperator_NE]		= TK_ne,
	[CXBinaryOperator_And]		= TK_bit_and,
	[CXBinaryOperator_Xor]		= TK_bit_xor,
	[CXBinaryOperator_Or]		= TK_bit_or,
	[CXBinaryOperator_LAnd]		= TK_log_and,
	[CXBinaryOperator_LOr]		= TK_log_or,
	[CXBinaryOperator_Assign]	= TK_copy,
	[CXBinaryOperator_MulAssign]	= TK_mult | TK_COMPOUND,
	[CXBinaryOperator_DivAssign]	= TK_div | TK_COMPOUND,
	[CXBinaryOperator_RemAssign]	= TK_mod | TK_COMPOUND,
	[CXBinaryOperator_AddAssign]	= TK_add | TK_COMPOUND,
	[CXBinaryOperator_SubAssign]	= TK_sub | TK_COMPOUND,
	[CXBinaryOperator_ShlAssign]	= TK_lshift | TK_COMPOUND,
	[CXBinaryOperator_ShrAssign]	= TK_rshift | TK_COMPOUND,
	[CXBinaryOperator_AndAssign]	= TK_bit_and | TK_COMPOUND,
	[CXBinaryOperator_XorAssign]	= TK_bit_xor | TK_COMPOUND,
	[CXBinaryOperator_OrAssign]	= TK_bit_or | TK_COMPOUND,
	[CXBinaryOperator_Comma]	= TK_comma
};

// [Claude] 0.9.0 5b node kinds of unary operators; 0 for __extension__, which is no node, and for one C does not
// have
static const long unary_tree_kinds[CXUnaryOperator_Last + 1] = {
	[CXUnaryOperator_PostInc]	= TK_inc,
	[CXUnaryOperator_PostDec]	= TK_inc | 1,
	[CXUnaryOperator_PreInc]	= TK_inc | 2,
	[CXUnaryOperator_PreDec]	= TK_inc | 3,
	[CXUnaryOperator_AddrOf]	= TK_addrof,
	[CXUnaryOperator_Deref]		= TK_deref,
	[CXUnaryOperator_Plus]		= TK_pos,
	[CXUnaryOperator_Minus]		= TK_neg,
	[CXUnaryOperator_Not]		= TK_bit_not,
	[CXUnaryOperator_LNot]		= TK_log_not,
	[CXUnaryOperator_Real]		= TK_cplx_real,
	[CXUnaryOperator_Imag]		= TK_cplx_imag
};

// [Claude] 0.9.0 5b an operator table's node kind, NONE outside the table or for an operator without one
#define OPERATOR_TREE_KIND(table, op, last)	((op) > 0 && (op) <= (last) && (table)[(op)] ? (table)[(op)] : NONE)
#define BINARY_TREE_KIND(op)	OPERATOR_TREE_KIND(binary_tree_kinds, op, CXBinaryOperator_Last)
#define UNARY_TREE_KIND(op)	OPERATOR_TREE_KIND(unary_tree_kinds, op, CXUnaryOperator_Last)

// [Claude] 0.9.0 5b the escapes that stand for one character (\e: GNU)
static const char simple_escapes[128] = {
	['n']	= '\n',
	['t']	= '\t',
	['r']	= '\r',
	['a']	= '\a',
	['b']	= '\b',
	['f']	= '\f',
	['v']	= '\v',
	['e']	= 033
};

////////////////////
// The bytes of a narrow string literal from its spelling, which libclang gives concatenated and escaped ("x\ty\000z"),
// without the terminating NUL; g_free() it, its length in *len. NULL for a wide one (L, u, U prefix)
static char * string_literal_decode(const char *spell, int *len) {

	const char	*pos = spell;
	GString		*out;

	if(!strncmp(pos, "u8", 2))
		pos += 2;

	if(*pos != '"')
		return NULL;

	out = g_string_new(NULL);
	for(pos++; *pos && *pos != '"'; pos++) {
		if(*pos != '\\') {
			g_string_append_c(out, *pos);
			continue;
		}
		pos++;
		if((unsigned char) *pos < sizeof(simple_escapes) && simple_escapes[(unsigned char) *pos]) {
			g_string_append_c(out, simple_escapes[(unsigned char) *pos]);
		}
		else if(*pos == 'x') {
			unsigned int value = 0;

			while(g_ascii_isxdigit(pos[1]))
				value = value * 16 + g_ascii_xdigit_value(*++pos);

			g_string_append_c(out, (char) value);
		}
		else if(*pos >= '0' && *pos <= '7') {
			unsigned int value = *pos - '0';

			for(int n = 1; n < 3 && pos[1] >= '0' && pos[1] <= '7'; n++)
				value = value * 8 + (*++pos - '0');

			g_string_append_c(out, (char) value);
		}
		else if(*pos == '\0') {
			pos--;
		}
		else {
			// \\ \" \' \?
			g_string_append_c(out, *pos);
		}
	}

	*len = (int) out->len;

	return g_string_free(out, FALSE);
}

////////////////////
// [Claude] 0.9.0 step 8d A string literal's raw_literals row: its bytes, a NUL in them included; its spelling when
// they cannot be decoded, as for a wide string. NONE when it cannot be stored
static long string_literal_resolve(struct collector *coll, CXCursor cursor) {

	CXString	cxspell = clang_getCursorSpelling(cursor);
	const char	*spell = clang_getCString(cxspell);
	int		len = 0;
	char		*bytes = string_literal_decode(spell, &len);
	long		id;

	if(bytes == NULL)
		id = literal_store(coll, spell, (int) strlen(spell));		// [Claude] 0.9.0 5e
	else
		id = literal_store(coll, bytes, len);

	g_free(bytes);
	clang_disposeString(cxspell);

	return id;
}

// [Claude] 0.9.0 step 8d An integer, character or floating literal's value, held by its node: the integer (an
// unsigned one's bits), a float's double bits. 0 when libclang cannot evaluate it
static int literal_get_value(CXCursor cursor, long *value) {

	CXEvalResult		result = clang_Cursor_Evaluate(cursor);
	CXEvalResultKind	rkind = result ? clang_EvalResult_getKind(result) : CXEval_UnExposed;
	int			found = 1;

	if(rkind == CXEval_Int) {
		if(clang_EvalResult_isUnsignedInt(result))
			*value = (long) clang_EvalResult_getAsUnsigned(result);
		else
			*value = (long) clang_EvalResult_getAsLongLong(result);

	}
	else if(rkind == CXEval_Float) {
		double real = clang_EvalResult_getAsDouble(result);

		memcpy(value, &real, sizeof(*value));
	}
	else {
		found = 0;
	}

	if(result)
		clang_EvalResult_dispose(result);

	return found;
}

////////////////////
// [Claude] 0.9.0 5d What an expr_add_<kind> builds from: the cursor and its expression children, where the node goes
struct expr_ctx {
	struct collector	*coll;
	struct function_data	*fd;
	CXCursor		cursor;
	GArray			*children;	// the cursor's expression children (CXCursor), expr_children
	int			depth;
	CXType			type;		// the node's type; a reference's is the conversion its parent applies
	CXType			conv;		// that conversion, CXType_Invalid for none
	long			idx;		// the node, once added
};

#define NOCONV			((CXType) { .kind = CXType_Invalid })
#define CTX_NODE(ctx)		g_array_index((ctx)->fd->nodes, struct node, (ctx)->idx)
#define CTX_CHILD(ctx, i)	g_array_index((ctx)->children, CXCursor, (i))

static long expr_add_converted(struct collector *, struct function_data *, CXCursor, int, CXType);

////////////////////
// [Claude] 0.9.0 5d A child expression of the node, one level down; its node index. Adding nodes can move the
// array, so a child is added before its parent's slot is addressed (expr_set_op)
static long expr_add_child(struct expr_ctx *ctx, unsigned int i) {

	return expr_add_converted(ctx->coll, ctx->fd, CTX_CHILD(ctx, i), ctx->depth + 1, NOCONV);
}

////////////////////
// [Claude] 0.9.0 5d An operand slot holding a node index
static void expr_set_op(struct expr_ctx *ctx, int slot, long child) {

	CTX_NODE(ctx).op[slot] = child;
}

////////////////////
// [Claude] 0.9.0 5d An operand slot holding a row id (stored as it is); NONE leaves it empty
static void expr_set_row(struct expr_ctx *ctx, int slot, long row) {

	CTX_NODE(ctx).op[slot] = row;
	if(row != NONE)
		CTX_NODE(ctx).raw |= 1 << slot;

}

////////////////////
// [Claude] 0.9.0 5d Add the node itself
static void expr_add_node(struct expr_ctx *ctx, enum tree_kind kind) {

	ctx->idx = tree_add_node(ctx->fd, ctx->coll, kind, ctx->cursor, ctx->depth);
}

////////////////////
// A reference to a variable, parameter, function or enum constant; its row comes in step 6.3. Its type is the
// conversion its parent applies, when there is one
static void expr_add_reference(struct expr_ctx *ctx) {

	CXCursor		ref = clang_getCursorReferenced(ctx->cursor);
	enum CXCursorKind	ref_kind = clang_getCursorKind(ref);
	enum tree_kind		kind;

	switch(ref_kind) {
		case CXCursor_ParmDecl:
			kind = TK_param_ref;
			break;

		case CXCursor_FunctionDecl:
			kind = TK_func_ref;
			break;

		case CXCursor_EnumConstantDecl:
			kind = TK_const_ref;
			break;

		default:
			kind = TK_var_ref;
			break;
	}

	expr_add_node(ctx, kind);
	if(ctx->conv.kind != CXType_Invalid)
		ctx->type = ctx->conv;

}

////////////////////
// An integer, floating, character or string literal: a string is a raw_literals row, any other literal's value is
// the node's ([Claude] 0.9.0 step 8d)
static void expr_add_literal(struct expr_ctx *ctx) {

	enum CXCursorKind	kind = clang_getCursorKind(ctx->cursor);
	long			value;

	switch(kind) {
		case CXCursor_IntegerLiteral:
			expr_add_node(ctx, TK_int_lit);
			break;

		case CXCursor_FloatingLiteral:
			expr_add_node(ctx, TK_float_lit);
			break;

		case CXCursor_CharacterLiteral:
			expr_add_node(ctx, TK_char_lit);
			break;

		default:
			expr_add_node(ctx, TK_str_lit);
			break;
	}

	if(kind == CXCursor_StringLiteral) {
		expr_set_row(ctx, 0, string_literal_resolve(ctx->coll, ctx->cursor));
	}
	else if(literal_get_value(ctx->cursor, &value)) {
		CTX_NODE(ctx).op[0] = value;
		CTX_NODE(ctx).raw |= OP_VALUE(0);
	}
}

////////////////////
static void expr_add_paren(struct expr_ctx *ctx) {

	expr_add_node(ctx, TK_paren);
	if(ctx->children->len > 0)
		expr_set_op(ctx, 0, expr_add_child(ctx, 0));

}

////////////////////
// A unary operator; 0 for one C does not have (a noop then)
static int expr_add_unary(struct expr_ctx *ctx) {

	long kind = UNARY_TREE_KIND(clang_getCursorUnaryOperatorKind(ctx->cursor));

	if(kind == NONE)
		return 0;

	if((kind & ~3) == TK_inc && cxtype_is_pointer(ctx->type))
		kind |= 4;

	// ~ on a complex value is the conjugate
	if(kind == TK_bit_not && clang_getCanonicalType(ctx->type).kind == CXType_Complex)
		kind = TK_conjugate;

	expr_add_node(ctx, kind);
	if(ctx->children->len > 0)
		expr_set_op(ctx, 0, expr_add_child(ctx, 0));

	return 1;
}

////////////////////
// A binary operator or compound assignment; pointer arithmetic: a pointer result marks it, pointer minus pointer is
// diff_ptr. 0 for one C does not have, or without both operands (a noop then)
static int expr_add_binary(struct expr_ctx *ctx) {

	long kind = BINARY_TREE_KIND(clang_getCursorBinaryOperatorKind(ctx->cursor));

	if(kind == NONE || ctx->children->len < 2)
		return 0;

	int base = kind & ~TK_COMPOUND;

	if(base == TK_add || base == TK_sub) {
		int left_ptr = cxtype_is_pointer(clang_getCursorType(CTX_CHILD(ctx, 0)));
		int right_ptr = cxtype_is_pointer(clang_getCursorType(CTX_CHILD(ctx, 1)));

		if(kind == TK_sub && left_ptr && right_ptr)
			kind = TK_diff_ptr;
		else if(left_ptr || right_ptr)
			kind |= TK_POINTER;

	}
	expr_add_node(ctx, kind);
	expr_set_op(ctx, 0, expr_add_child(ctx, 0));
	expr_set_op(ctx, 1, expr_add_child(ctx, 1));

	return 1;
}

////////////////////
static void expr_add_conditional(struct expr_ctx *ctx) {

	expr_add_node(ctx, TK_cond);
	for(unsigned int i = 0; i < ctx->children->len && i < 3; i++)
		expr_set_op(ctx, i, expr_add_child(ctx, i));

}

////////////////////
// The array or pointer first, whichever side it is written on (i[p])
static void expr_add_subscript(struct expr_ctx *ctx) {

	int swap = 0;

	if(ctx->children->len == 2) {
		CXType left = clang_getCursorType(CTX_CHILD(ctx, 0));
		CXType right = clang_getCursorType(CTX_CHILD(ctx, 1));

		swap = !cxtype_is_pointer(left) && cxtype_is_pointer(right);
	}

	expr_add_node(ctx, TK_subscript);
	if(ctx->children->len == 2) {
		expr_set_op(ctx, 0, expr_add_child(ctx, swap ? 1 : 0));
		expr_set_op(ctx, 1, expr_add_child(ctx, swap ? 0 : 1));
	}
}

////////////////////
// s.f or p->f; op_b, the field, comes in step 6.3
static void expr_add_member(struct expr_ctx *ctx) {

	int is_ptr = 0;

	if(ctx->children->len > 0) {
		CXType object = clang_getCursorType(CTX_CHILD(ctx, 0));

		is_ptr = cxtype_is_pointer(object);
	}

	expr_add_node(ctx, is_ptr ? TK_member_ptr : TK_member);
	if(ctx->children->len > 0)
		expr_set_op(ctx, 0, expr_add_child(ctx, 0));

}

////////////////////
// op_a the callee; the arguments by containment
static void expr_add_call(struct expr_ctx *ctx) {

	expr_add_node(ctx, TK_call);
	if(ctx->children->len > 0)
		expr_set_op(ctx, 0, expr_add_child(ctx, 0));

	for(unsigned int i = 1; i < ctx->children->len; i++)
		expr_add_child(ctx, i);

}

////////////////////
// op_a the operand, op_b the type cast to
static void expr_add_cast(struct expr_ctx *ctx) {

	expr_add_node(ctx, TK_cast);
	if(ctx->children->len > 0)
		expr_set_op(ctx, 0, expr_add_child(ctx, ctx->children->len - 1));

	expr_set_row(ctx, 1, cxtype_get_dtype_or_none(ctx->coll, ctx->type));
}

////////////////////
static void expr_add_compound_literal(struct expr_ctx *ctx) {

	expr_add_node(ctx, TK_compound_lit);
	if(ctx->children->len > 0)
		expr_set_op(ctx, 0, expr_add_child(ctx, ctx->children->len - 1));

}

////////////////////
// An initializer list: its elements by containment, in order
static void expr_add_construct(struct expr_ctx *ctx) {

	expr_add_node(ctx, TK_construct);
	for(unsigned int i = 0; i < ctx->children->len; i++)
		expr_add_child(ctx, i);

}

////////////////////
// sizeof, _Alignof, __alignof__: of an expression, or of a type libclang names by a type reference
static void expr_add_sizeof(struct expr_ctx *ctx) {

	char	*token = cursor_get_first_token(ctx->coll, ctx->cursor);
	int	is_align = token && strstr(token, "lignof") != NULL;

	// of an expression when the expression runs to its end; an array size in a type operand (sizeof(S[3])) does not
	int of_expr = 0;

	if(ctx->children->len > 0) {
		CXSourceRange	operand = clang_getCursorExtent(CTX_CHILD(ctx, 0));
		CXSourceRange	whole = clang_getCursorExtent(ctx->cursor);
		unsigned int	operand_end = macro_get_expansion_offset(clang_getRangeEnd(operand));
		unsigned int	whole_end = macro_get_expansion_offset(clang_getRangeEnd(whole));

		of_expr = operand_end == whole_end;
	}

	g_free(token);
	if(of_expr && !is_align) {
		expr_add_node(ctx, TK_sizeof_expr);
		expr_set_op(ctx, 0, expr_add_child(ctx, 0));
		return;
	}

	expr_add_node(ctx, is_align ? TK_alignof : TK_sizeof_type);

	CXCursor	ref = clang_getNullCursor();
	GArray		*all = cursor_get_children(ctx->cursor);

	for(unsigned int i = 0; i < all->len; i++) {
		if(clang_getCursorKind(g_array_index(all, CXCursor, i)) == CXCursor_TypeRef)
			ref = g_array_index(all, CXCursor, i);

	}
	g_array_free(all, TRUE);

	if(!clang_Cursor_isNull(ref) && type_ref_is_whole_operand(ctx->coll, ctx->cursor, ref))
		expr_set_row(ctx, 0, cxtype_get_dtype_or_none(ctx->coll, clang_getCursorType(ref)));
	else if(of_expr)
		expr_set_op(ctx, 0, expr_add_child(ctx, 0));		// __alignof__ expr

}

////////////////////
// &&label: op_a, its label node, resolved with the gotos
static void expr_add_label_addr(struct expr_ctx *ctx) {

	expr_add_node(ctx, TK_label_addr);
	g_array_append_val(ctx->fd->gotos, ctx->idx);
}

////////////////////
// ({ ... }): its block by containment
static void expr_add_stmt_expr(struct expr_ctx *ctx) {

	GArray *all = cursor_get_children(ctx->cursor);

	expr_add_node(ctx, TK_stmt_expr);
	for(unsigned int i = 0; i < all->len; i++) {
		if(clang_getCursorKind(g_array_index(all, CXCursor, i)) == CXCursor_CompoundStmt)
			stmt_add(ctx->coll, ctx->fd, g_array_index(all, CXCursor, i), ctx->depth + 1);

	}
	g_array_free(all, TRUE);
}

////////////////////
// _Generic: its operands by containment
static void expr_add_generic(struct expr_ctx *ctx) {

	expr_add_node(ctx, TK_generic);
	for(unsigned int i = 0; i < ctx->children->len; i++)
		expr_add_child(ctx, i);

}

////////////////////
// [Claude] 0.9.0 5d Whether an unexposed expression is __builtin_va_arg(ap, type): libclang has no kind for it, its
// first token tells
static int expr_is_va_arg(struct collector *coll, CXCursor cursor) {

	char	*token = cursor_get_first_token(coll, cursor);
	int	is_va_arg = token && !strcmp(token, "__builtin_va_arg");

	g_free(token);

	return is_va_arg;
}

////////////////////
// __builtin_va_arg(ap, type): op_a the list, op_b the type
static void expr_add_va_arg(struct expr_ctx *ctx) {

	expr_add_node(ctx, TK_va_arg);
	if(ctx->children->len > 0)
		expr_set_op(ctx, 0, expr_add_child(ctx, 0));

	expr_set_row(ctx, 1, cxtype_get_dtype_or_none(ctx->coll, ctx->type));
}

////////////////////
// What libclang does not expose: a noop holding its operands
static void expr_add_noop(struct expr_ctx *ctx) {

	expr_add_node(ctx, TK_noop);
	for(unsigned int i = 0; i < ctx->children->len; i++)
		expr_add_child(ctx, i);

}

////////////////////
// Node for an expression cursor and everything under it, conv the conversion its parent applies; returns the node
// index ([Claude] 0.9.0 5d each kind's node is an expr_add_<kind>)
static long expr_add_converted(struct collector *coll, struct function_data *fd, CXCursor cursor, int depth, CXType conv) {

	enum CXCursorKind	kind = clang_getCursorKind(cursor);
	GArray			*children = expr_children(cursor);
	CXCursor		inner = implicit_conversion_get_child(cursor, children);
	long			idx;

	// an implicit conversion: no node, its type goes to a reference beneath (the outermost one)
	if(!clang_Cursor_isNull(inner)) {
		idx = expr_add_converted(coll, fd, inner, depth, conv.kind != CXType_Invalid ? conv : clang_getCursorType(cursor));
		g_array_free(children, TRUE);
		return idx;
	}

	// __extension__ is no node either
	if(kind == CXCursor_UnaryOperator && clang_getCursorUnaryOperatorKind(cursor) == CXUnaryOperator_Extension &&
	   children->len == 1) {
		idx = expr_add_converted(coll, fd, g_array_index(children, CXCursor, 0), depth, conv);
		g_array_free(children, TRUE);
		return idx;
	}

	// an unexposed expression around a lone operand, not __builtin_va_arg: nothing of its own to record
	int is_va_arg = kind == CXCursor_UnexposedExpr && expr_is_va_arg(coll, cursor);

	if(kind == CXCursor_UnexposedExpr && !is_va_arg && children->len == 1) {
		idx = expr_add_converted(coll, fd, g_array_index(children, CXCursor, 0), depth, conv);
		g_array_free(children, TRUE);
		return idx;
	}

	struct expr_ctx ctx = {
		.coll		= coll,
		.fd		= fd,
		.cursor		= cursor,
		.children	= children,
		.depth		= depth,
		.type		= clang_getCursorType(cursor),
		.conv		= conv,
		.idx		= NONE
	};
	int added = 1;

	// [Claude] 0.9.0 5d a switch: every case only hands the node to its expr_add_<kind>
	switch(kind) {
		case CXCursor_DeclRefExpr:
			expr_add_reference(&ctx);
			break;

		case CXCursor_IntegerLiteral:
		case CXCursor_FloatingLiteral:
		case CXCursor_CharacterLiteral:
		case CXCursor_StringLiteral:
			expr_add_literal(&ctx);
			break;

		case CXCursor_ParenExpr:
			expr_add_paren(&ctx);
			break;

		case CXCursor_UnaryOperator:
			added = expr_add_unary(&ctx);
			break;

		case CXCursor_BinaryOperator:
		case CXCursor_CompoundAssignOperator:
			added = expr_add_binary(&ctx);
			break;

		case CXCursor_ConditionalOperator:
			expr_add_conditional(&ctx);
			break;

		case CXCursor_ArraySubscriptExpr:
			expr_add_subscript(&ctx);
			break;

		case CXCursor_MemberRefExpr:
			expr_add_member(&ctx);
			break;

		case CXCursor_CallExpr:
			expr_add_call(&ctx);
			break;

		case CXCursor_CStyleCastExpr:
			expr_add_cast(&ctx);
			break;

		case CXCursor_CompoundLiteralExpr:
			expr_add_compound_literal(&ctx);
			break;

		case CXCursor_InitListExpr:
			expr_add_construct(&ctx);
			break;

		case CXCursor_UnaryExpr:
			expr_add_sizeof(&ctx);
			break;

		case CXCursor_AddrLabelExpr:
			expr_add_label_addr(&ctx);
			break;

		case CXCursor_StmtExpr:
			expr_add_stmt_expr(&ctx);
			break;

		case CXCursor_GenericSelectionExpr:
			expr_add_generic(&ctx);
			break;

		case CXCursor_UnexposedExpr:
			added = is_va_arg;
			if(is_va_arg)
				expr_add_va_arg(&ctx);

			break;

		default:
			added = 0;
			break;
	}

	if(!added)
		expr_add_noop(&ctx);

	CTX_NODE(&ctx).dtype = cxtype_get_dtype_or_none(coll, ctx.type);
	CTX_NODE(&ctx).bound_right = fd->nodes->len - 1;
	g_array_free(children, TRUE);

	return ctx.idx;
}

////////////////////
// Node for an expression cursor and everything under it, with no conversion from its parent; returns the node index
long expr_add(struct collector *coll, struct function_data *fd, CXCursor cursor, int depth) {

	return expr_add_converted(coll, fd, cursor, depth, NOCONV);
}

////////////////////
// The expressions directly under a cursor (a statement libclang does not expose, an asm's operands), each a node at
// depth, by containment
void expr_add_children(struct collector *coll, struct function_data *fd, CXCursor cursor, int depth) {

	GArray *children = expr_children(cursor);

	for(unsigned int i = 0; i < children->len; i++)
		expr_add(coll, fd, g_array_index(children, CXCursor, i), depth);

	g_array_free(children, TRUE);

	return;
}

////////////////////
// [Claude] 0.9.0 6 The call the compiler makes for a variable declared with __attribute__((cleanup(...))) (var, and
// function its cleanup function: _cleanup_free_ char *buf gives freep(&buf)), on every exit from the variable's
// block. No expression is written for it, so its nodes are made here: an implicit_call_expr (op_a IC_CLEANUP, a
// value), laid out as a call: the function's reference, then the variable's address. Each node's cursor is the
// declaration it refers to, which references_queue resolves as it does a written reference's. The node index
long expr_add_cleanup_call(struct collector *coll, struct function_data *fd, CXCursor var, CXCursor function, int depth) {

	CXType	function_type = clang_getCursorType(function);
	CXType	result_type = clang_getResultType(function_type);
	CXType	var_type = clang_getCursorType(var);
	long	call = tree_add_node(fd, coll, TK_implicit_call_expr, var, depth);
	long	callee = tree_add_node(fd, coll, TK_func_ref, function, depth + 1);
	long	address = tree_add_node(fd, coll, TK_addrof, var, depth + 1);
	long	operand = tree_add_node(fd, coll, TK_var_ref, var, depth + 2);

#define NODE_AT(n)	g_array_index(fd->nodes, struct node, (n))
	NODE_AT(call).op[0]		= IC_CLEANUP;
	NODE_AT(call).raw		|= OP_VALUE(0);
	NODE_AT(call).dtype		= cxtype_get_dtype_or_none(coll, result_type);
	NODE_AT(call).bound_right	= operand;
	NODE_AT(callee).dtype		= cxtype_get_dtype_or_none(coll, function_type);
	NODE_AT(callee).bound_right	= callee;
	NODE_AT(address).op[0]		= operand;		// [Claude] 0.9.0 6 its operand, as expr_set_op gives a written &x
	NODE_AT(address).bound_right	= operand;		// its type, a pointer to the variable's, is not a clang type here
	NODE_AT(operand).dtype		= cxtype_get_dtype_or_none(coll, var_type);
	NODE_AT(operand).bound_right	= operand;
#undef NODE_AT

	return call;
}
