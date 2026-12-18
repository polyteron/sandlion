#include<stdio.h>
#include<string.h>
#include<glib.h>
#include<clang-c/Index.h>

#include "collector.h"


////////////////////
// Append a node, returns its index; bound_right is set by the caller once the children are in
long tree_add_node(struct function_data *fd, struct collector *coll, enum tree_kind kind, CXCursor cursor, int depth) {

	struct node node = {
		.kind		= kind,
		.dtype		= NONE,		// [Claude] 0.9.0 step 6.2
		.raw		= 0,
		.op		= { NONE, NONE, NONE },
		.bound_right	= NONE,
		.depth		= depth,
		.cursor		= cursor
	};

	g_array_append_val(fd->nodes, node);

	return fd->nodes->len - 1;
}

////////////////////
// for ( init ; cond ; incr ) body: which header part each child of a for statement is
// Children only exist for the parts that are present, so they are placed by the header's ';' and ')' tokens
// roles[i] is 0 init, 1 cond, 2 incr, 3 body
static void stmt_for_get_parts(struct collector *coll, CXCursor cursor, GArray *children, int *roles) {

	CXToken		*tokens;
	unsigned int	n_tokens;
	unsigned int	semi[2] = { 0, 0 }, rparen = 0;
	int		n_semi = 0, depth = 0, found = 0;

	clang_tokenize(coll->tu, clang_getCursorExtent(cursor), &tokens, &n_tokens);

	for(unsigned int i = 0; i < n_tokens && !found; i++) {
		if(clang_getTokenKind(tokens[i]) != CXToken_Punctuation)
			continue;

		CXString	cxspell = clang_getTokenSpelling(coll->tu, tokens[i]);
		const char	*spell  = clang_getCString(cxspell);

		if(!strcmp(spell, "(")) {
			depth++;
		}
		else if(!strcmp(spell, ")")) {
			if(--depth == 0) {
				rparen = macro_get_expansion_offset(clang_getTokenLocation(coll->tu, tokens[i]));
				found = 1;
			}
		}
		else if(!strcmp(spell, ";") && depth == 1 && n_semi < 2) {
			semi[n_semi++] = macro_get_expansion_offset(clang_getTokenLocation(coll->tu, tokens[i]));
		}

		clang_disposeString(cxspell);
	}
	clang_disposeTokens(coll->tu, tokens, n_tokens);

	for(unsigned int i = 0; i < children->len; i++) {
		CXCursor child = g_array_index(children, CXCursor, i);

		if(!found || n_semi < 2) {
			// Header not readable (macro-made for loop): the last child is the body, the rest are taken in order
			roles[i] = (i == children->len - 1) ? 3 : (int) i;
			continue;
		}

		unsigned int at = macro_get_expansion_offset(clang_getRangeStart(clang_getCursorExtent(child)));
		if(at > rparen)
			roles[i] = 3;
		else if(at > semi[1])
			roles[i] = 2;
		else if(at > semi[0])
			roles[i] = 1;
		else
			roles[i] = 0;
	}

	return;
}

////////////////////
// Child statements of a node, each one a node at depth + 1
static void stmt_add_children(struct collector *coll, struct function_data *fd, GArray *children, unsigned int from, int depth) {

	for(unsigned int i = from; i < children->len; i++)
		stmt_add(coll, fd, g_array_index(children, CXCursor, i), depth);

	return;
}

////////////////////
// [Claude] 0.9.0 5d Whether a statement is an attributed one (__attribute__((fallthrough)); [[likely]] if ...):
// libclang has no kind for them and gives an unexposed statement whose last child is the statement it applies to
static int stmt_is_attributed(CXCursor cursor, GArray *children) {

	if(clang_getCursorKind(cursor) != CXCursor_UnexposedStmt || children->len == 0)
		return 0;

	CXCursor		last = g_array_index(children, CXCursor, children->len - 1);
	enum CXCursorKind	last_kind = clang_getCursorKind(last);

	return clang_isStatement(last_kind);
}

////////////////////
// [Claude] 0.9.0 5d One statement being added
struct stmt_ctx {
	struct collector	*coll;
	struct function_data	*fd;
	CXCursor		cursor;
	GArray			*children;	// the cursor's children (CXCursor), cursor_get_children
	int			depth;
	long			idx;		// the node, once added
};

#define CTX_NODE(ctx)		g_array_index((ctx)->fd->nodes, struct node, (ctx)->idx)
#define CTX_CHILD(ctx, i)	g_array_index((ctx)->children, CXCursor, (i))

////////////////////
// [Claude] 0.9.0 5d The statement's node
static void stmt_add_node(struct stmt_ctx *ctx, enum tree_kind kind) {

	ctx->idx = tree_add_node(ctx->fd, ctx->coll, kind, ctx->cursor, ctx->depth);
}

////////////////////
// [Claude] 0.9.0 5d A child statement, one level down; its node index
static long stmt_add_child(struct stmt_ctx *ctx, unsigned int i) {

	return stmt_add(ctx->coll, ctx->fd, CTX_CHILD(ctx, i), ctx->depth + 1);
}

////////////////////
// [Claude] 0.9.0 5d A child expression, one level down; its node index
static long stmt_add_child_expression(struct stmt_ctx *ctx, unsigned int i) {

	return expr_add(ctx->coll, ctx->fd, CTX_CHILD(ctx, i), ctx->depth + 1);
}

////////////////////
// [Claude] 0.9.0 5d An operand slot holding a node index. Adding nodes can move the array, so the child is added
// (as the argument) before the slot is addressed
static void stmt_set_op(struct stmt_ctx *ctx, int slot, long child) {

	CTX_NODE(ctx).op[slot] = child;
}

////////////////////
// [Claude] 0.9.0 5d A block, label or default: the node, then its children as statements
static void stmt_add_with_statements(struct stmt_ctx *ctx, enum tree_kind kind) {

	stmt_add_node(ctx, kind);
	stmt_add_children(ctx->coll, ctx->fd, ctx->children, 0, ctx->depth + 1);
}

////////////////////
// [Claude] 0.9.0 5d goto_ind or return: op_a the expression, when there is one
static void stmt_add_with_expression(struct stmt_ctx *ctx, enum tree_kind kind) {

	stmt_add_node(ctx, kind);
	if(ctx->children->len > 0)
		stmt_set_op(ctx, 0, stmt_add_child_expression(ctx, 0));

}

////////////////////
// [Claude] 0.9.0 step 6.2 A declaration statement; each variable's initializer, recorded for
// variables.initializer_id ([Claude] 0.9.0 6 and its cleanup function's implicit call)
static void stmt_add_decl(struct stmt_ctx *ctx) {

	stmt_add_node(ctx, TK_decl);
	for(unsigned int i = 0; i < ctx->children->len; i++) {
		CXCursor	var = CTX_CHILD(ctx, i);
		GArray		*parts;

		if(clang_getCursorKind(var) != CXCursor_VarDecl)
			continue;

		parts = cursor_get_children(var);
		for(unsigned int j = 0; j < parts->len; j++) {
			CXCursor		part = g_array_index(parts, CXCursor, j);
			enum CXCursorKind	part_kind = clang_getCursorKind(part);

			// the initializer is the last part that is an expression
			if(j == parts->len - 1 && clang_isExpression(part_kind)) {
				struct init_site init = { var, expr_add(ctx->coll, ctx->fd, part, ctx->depth + 1) };
				g_array_append_val(ctx->fd->inits, init);
			}
		}
		g_array_free(parts, TRUE);

		// [Claude] 0.9.0 6 a cleanup function: its implicit call, after the initializer
		CXCursor cleanup = variable_get_cleanup_function(ctx->coll, var);

		if(!clang_Cursor_isNull(cleanup))
			expr_add_cleanup_call(ctx->coll, ctx->fd, var, cleanup, ctx->depth + 1);

	}
}

////////////////////
// [Claude] 0.9.0 5d asm: the node, then its operands ([Claude] 0.9.0 step 6.2)
static void stmt_add_asm(struct stmt_ctx *ctx) {

	stmt_add_node(ctx, TK_asm);
	expr_add_children(ctx->coll, ctx->fd, ctx->cursor, ctx->depth + 1);
}

////////////////////
// [Claude] 0.9.0 5d case value: sub-statement, or case low ... high: sub-statement
static void stmt_add_case(struct stmt_ctx *ctx) {

	unsigned int n = ctx->children->len;

	stmt_add_node(ctx, n > 2 ? TK_case_range : TK_case);
	if(n > 0)
		stmt_set_op(ctx, 0, stmt_add_child_expression(ctx, 0));

	if(n > 2)
		stmt_set_op(ctx, 1, stmt_add_child_expression(ctx, 1));

	if(n > 1)
		stmt_add_child(ctx, n - 1);

}

////////////////////
// [Claude] 0.9.0 5d if: op_a the condition, op_b then, op_c else
static void stmt_add_if(struct stmt_ctx *ctx) {

	unsigned int n = ctx->children->len;

	stmt_add_node(ctx, TK_if);
	if(n > 0)
		stmt_set_op(ctx, 0, stmt_add_child_expression(ctx, 0));

	if(n > 1)
		stmt_set_op(ctx, 1, stmt_add_child(ctx, 1));

	if(n > 2)
		stmt_set_op(ctx, 2, stmt_add_child(ctx, 2));

}

////////////////////
// [Claude] 0.9.0 5d switch or while: op_a the condition; the body by containment
static void stmt_add_switch_or_while(struct stmt_ctx *ctx, enum tree_kind kind) {

	stmt_add_node(ctx, kind);
	if(ctx->children->len > 0)
		stmt_set_op(ctx, 0, stmt_add_child_expression(ctx, 0));

	stmt_add_children(ctx->coll, ctx->fd, ctx->children, 1, ctx->depth + 1);
}

////////////////////
// [Claude] 0.9.0 5d do: the body by containment; op_a the condition
static void stmt_add_do(struct stmt_ctx *ctx) {

	unsigned int n = ctx->children->len;

	stmt_add_node(ctx, TK_do);
	if(n > 0)
		stmt_add_child(ctx, 0);

	if(n > 1)
		stmt_set_op(ctx, 0, stmt_add_child_expression(ctx, 1));

}

////////////////////
// [Claude] 0.9.0 5d for: op_a init, op_b cond, op_c incr (stmt_for_get_parts places them); the body by containment
static void stmt_add_for(struct stmt_ctx *ctx) {

	int roles[ctx->children->len + 1];

	stmt_add_node(ctx, TK_for);
	stmt_for_get_parts(ctx->coll, ctx->cursor, ctx->children, roles);

	for(unsigned int i = 0; i < ctx->children->len; i++) {
		CXCursor child = CTX_CHILD(ctx, i);

		if(roles[i] == 3)
			stmt_add_child(ctx, i);
		else if(clang_getCursorKind(child) == CXCursor_DeclStmt)
			stmt_set_op(ctx, roles[i], stmt_add_child(ctx, i));
		else
			stmt_set_op(ctx, roles[i], stmt_add_child_expression(ctx, i));

	}
}

////////////////////
// [Claude] 0.9.0 5d goto: op_a is the label's node, set by stmt_resolve_gotos once the function is walked
static void stmt_add_goto(struct stmt_ctx *ctx) {

	stmt_add_node(ctx, TK_goto);
	g_array_append_val(ctx->fd->gotos, ctx->idx);
}

////////////////////
// [Claude] 0.9.0 5d Any other cursor: an expression used as a statement; an attributed statement, a noop holding
// the statement; anything else a noop with its expression operands ([Claude] 0.9.0 step 6.2)
static void stmt_add_other(struct stmt_ctx *ctx) {

	enum CXCursorKind kind = clang_getCursorKind(ctx->cursor);

	if(clang_isExpression(kind)) {
		ctx->idx = expr_add(ctx->coll, ctx->fd, ctx->cursor, ctx->depth);
	}
	else if(stmt_is_attributed(ctx->cursor, ctx->children)) {
		stmt_add_with_statements(ctx, TK_noop);
	}
	else {
		stmt_add_node(ctx, TK_noop);
		expr_add_children(ctx->coll, ctx->fd, ctx->cursor, ctx->depth + 1);
	}
}

////////////////////
// Node for one statement and everything under it, returns the node index
//	if		op_a cond, op_b then, op_c else
//	for		op_a init, op_b cond, op_c incr; body by containment
//	while do switch	op_a cond; body by containment
//	case		op_a value, op_b range end (case_range)
//	goto		op_a label node, resolved after the function is walked
//	goto_ind return	op_a expression ([Claude] 0.9.0 step 6.2)
// [Claude] 0.9.0 step 6.2 not static: a statement expression holds a block (expressions.c)
// [Claude] 0.9.0 5d a switch: every case hands the statement to its stmt_add_<kind>
long stmt_add(struct collector *coll, struct function_data *fd, CXCursor cursor, int depth) {

	struct stmt_ctx ctx = {
		.coll		= coll,
		.fd		= fd,
		.cursor		= cursor,
		.children	= cursor_get_children(cursor),
		.depth		= depth,
		.idx		= NONE
	};

	switch(clang_getCursorKind(cursor)) {
		case CXCursor_CompoundStmt:
			stmt_add_with_statements(&ctx, TK_block);
			break;

		case CXCursor_DeclStmt:
			stmt_add_decl(&ctx);
			break;

		case CXCursor_NullStmt:
			stmt_add_node(&ctx, TK_noop);
			break;

		case CXCursor_GCCAsmStmt:
		case CXCursor_MSAsmStmt:
			stmt_add_asm(&ctx);
			break;

		case CXCursor_LabelStmt:
			stmt_add_with_statements(&ctx, TK_label);
			break;

		case CXCursor_CaseStmt:
			stmt_add_case(&ctx);
			break;

		case CXCursor_DefaultStmt:
			stmt_add_with_statements(&ctx, TK_default);
			break;

		case CXCursor_IfStmt:
			stmt_add_if(&ctx);
			break;

		case CXCursor_SwitchStmt:
			stmt_add_switch_or_while(&ctx, TK_switch);
			break;

		case CXCursor_WhileStmt:
			stmt_add_switch_or_while(&ctx, TK_while);
			break;

		case CXCursor_DoStmt:
			stmt_add_do(&ctx);
			break;

		case CXCursor_ForStmt:
			stmt_add_for(&ctx);
			break;

		case CXCursor_GotoStmt:
			stmt_add_goto(&ctx);
			break;

		case CXCursor_IndirectGotoStmt:
			stmt_add_with_expression(&ctx, TK_goto_ind);
			break;

		case CXCursor_ContinueStmt:
			stmt_add_node(&ctx, TK_continue);
			break;

		case CXCursor_BreakStmt:
			stmt_add_node(&ctx, TK_break);
			break;

		case CXCursor_ReturnStmt:
			stmt_add_with_expression(&ctx, TK_return);
			break;

		default:
			stmt_add_other(&ctx);
			break;
	}

	CTX_NODE(&ctx).bound_right = fd->nodes->len - 1;

	g_array_free(ctx.children, TRUE);

	return ctx.idx;
}

////////////////////
static enum CXChildVisitResult visit_label_ref(CXCursor cursor, CXCursor parent, CXClientData data) {

	if(clang_getCursorKind(cursor) == CXCursor_LabelRef) {
		*(CXCursor *) data = clang_getCursorReferenced(cursor);
		return CXChildVisit_Break;
	}

	return CXChildVisit_Continue;
}

////////////////////
// Point each goto's op_a at its label's node
// [Claude] 0.9.0 step 6.2 and each label address's (&&label) by the label's name, its second token: libclang
// gives it no reference, and the label its LabelRef child references is not equal to the label statement's cursor
static void stmt_resolve_gotos(struct collector *coll, struct function_data *fd) {

	for(unsigned int i = 0; i < fd->gotos->len; i++) {
		long		goto_idx = g_array_index(fd->gotos, long, i);
		struct node	*node = &g_array_index(fd->nodes, struct node, goto_idx);
		CXCursor	label = clang_getCursorReferenced(node->cursor);

		// Older libclang only has the label through the goto's LabelRef child
		if(clang_Cursor_isNull(label) || clang_getCursorKind(label) != CXCursor_LabelStmt) {
			label = clang_getNullCursor();
			clang_visitChildren(node->cursor, &visit_label_ref, &label);
		}
		// [Claude] 0.9.0 step 6.2
		if(node->kind == TK_label_addr) {
			CXToken		*tokens;
			unsigned int	n_tokens;
			char		*name = NULL;

			clang_tokenize(coll->tu, clang_getCursorExtent(node->cursor), &tokens, &n_tokens);
			if(n_tokens > 1) {
				CXString cxspell = clang_getTokenSpelling(coll->tu, tokens[1]);
				name = g_strdup(clang_getCString(cxspell));
				clang_disposeString(cxspell);
			}
			clang_disposeTokens(coll->tu, tokens, n_tokens);

			for(unsigned int j = 0; name && j < fd->nodes->len; j++) {
				struct node	*target = &g_array_index(fd->nodes, struct node, j);
				CXString	cxlabel;

				if(target->kind != TK_label)
					continue;

				cxlabel = clang_getCursorSpelling(target->cursor);
				if(!strcmp(clang_getCString(cxlabel), name))
					node->op[0] = j;

				clang_disposeString(cxlabel);
			}
			g_free(name);
			continue;
		}
		if(clang_Cursor_isNull(label))
			continue;

		for(unsigned int j = 0; j < fd->nodes->len; j++) {
			struct node *target = &g_array_index(fd->nodes, struct node, j);
			if(target->kind == TK_label && clang_equalCursors(target->cursor, label)) {
				node->op[0] = j;
				break;
			}
		}
	}

	return;
}

////////////////////
// Tree for a function definition: the body's compound statement is the root (index 0)
void function_process_body(struct collector *coll, struct function_data *fd) {

	GArray		*children = cursor_get_children(fd->cursor);
	CXCursor	body = clang_getNullCursor();

	for(unsigned int i = 0; i < children->len; i++) {
		CXCursor child = g_array_index(children, CXCursor, i);
		if(clang_getCursorKind(child) == CXCursor_CompoundStmt)
			body = child;
	}
	g_array_free(children, TRUE);

	if(clang_Cursor_isNull(body))
		return;

	stmt_add(coll, fd, body, 0);
	stmt_resolve_gotos(coll, fd);

	return;
}
