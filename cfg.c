#include<stdio.h>
#include<glib.h>
#include<clang-c/Index.h>

#include "collector.h"

// Basic blocks and CFG edges of a function, built from its statement tree
//
// Conditions get blocks of their own (eval, loop_eval), so a condition's outcome is the out-edge taken:
// EDGE_BRANCH marks the true side, the false side has neither EDGE_BRANCH nor EDGE_REGULAR.
// Blocks with no predecessors are kept: code after a return, break or goto is unreachable but still has a block.
// Empty blocks that only pass control on are removed once the function is built.

////////////////////
struct cfg_ctx {
	struct function_data	*fd;

	long		break_to;
	long		continue_to;
	long		switch_eval;
	int		has_default;

	int		branch_depth;
	int		loop_depth;

	// label node -> block, gotos waiting for their label's block: (block, label node, goto node)
	GHashTable	*label_blocks;
	GArray		*gotos;
};

#define NODE(fd,n)	g_array_index((fd)->nodes, struct node, (n))
#define BLOCK(fd,n)	g_array_index((fd)->blocks, struct block, (n))

static long cfg_build(struct cfg_ctx *, long, long);

////////////////////
static long cfg_new_block(struct cfg_ctx *ctx, enum block_kind kind) {

	struct block block = {
		.kind		= kind,
		.branch_depth	= ctx->branch_depth,
		.loop_depth	= ctx->loop_depth,
		.first_node	= NONE,
		.last_node	= NONE,
		.has_source	= 0
	};

	g_array_append_val(ctx->fd->blocks, block);

	return ctx->fd->blocks->len - 1;
}

////////////////////
static void cfg_add_edge(struct function_data *fd, long origin, long dest, unsigned int flags) {

	if(origin == NONE || dest == NONE)
		return;

	struct edge edge = { origin, dest, flags };
	g_array_append_val(fd->edges, edge);

	return;
}

////////////////////
// Put a statement or condition node in a block
// [Claude] 0.9.0 the SRG's call-site attribution is gone (nothing read it)
static void cfg_append_node(struct cfg_ctx *ctx, long block_idx, long node_idx) {

	struct function_data	*fd = ctx->fd;
	struct block		*block = &BLOCK(fd, block_idx);

	if(block->first_node == NONE)
		block->first_node = node_idx;

	block->last_node  = node_idx;
	block->has_source = 1;

	return;
}

////////////////////
// A block to put code in: the current one, or a new unreachable one after a jump
static long cfg_ensure_block(struct cfg_ctx *ctx, long cur) {

	return cur != NONE ? cur : cfg_new_block(ctx, BK_normal);
}

////////////////////
// Block for a condition: the current block when it is still empty, otherwise a new one after it
static long cfg_new_eval_block(struct cfg_ctx *ctx, long cur, enum block_kind kind, unsigned int in_flags) {

	struct block *block = cur != NONE ? &BLOCK(ctx->fd, cur) : NULL;

	if(block && block->kind == BK_normal && block->first_node == NONE && !(in_flags & EDGE_LOOP)) {
		block->kind = kind;
		return cur;
	}

	long eval = cfg_new_block(ctx, kind);
	cfg_add_edge(ctx->fd, cur, eval, EDGE_REGULAR | in_flags);

	return eval;
}

////////////////////
// Direct children of a node in order, NONE past the last
static long tree_first_child(struct function_data *fd, long idx) {

	return idx + 1 <= NODE(fd, idx).bound_right ? idx + 1 : NONE;
}

static long tree_next_child(struct function_data *fd, long parent, long child) {

	long next = NODE(fd, child).bound_right + 1;

	return next <= NODE(fd, parent).bound_right ? next : NONE;
}

////////////////////
// The child of a node that isn't in one of its op slots: a loop or switch body, a case's statement
static long tree_get_body_child(struct function_data *fd, long idx) {

	struct node *node = &NODE(fd, idx);
	long body = NONE;

	for(long child = tree_first_child(fd, idx); child != NONE; child = tree_next_child(fd, idx, child)) {
		if(child == node->op[0] || child == node->op[1] || child == node->op[2])
			continue;

		// [Claude] 0.9.0 step 6.2 calls are inside expressions now, never loose children to skip
		body = child;
	}

	return body;
}

////////////////////
static long cfg_build_if(struct cfg_ctx *ctx, long idx, long cur) {

	struct function_data	*fd = ctx->fd;
	struct node		node = NODE(fd, idx);

	long eval = cfg_new_eval_block(ctx, cur, BK_eval, 0);
	if(node.op[0] != NONE)
		cfg_append_node(ctx, eval, node.op[0]);

	ctx->branch_depth++;

	long then_block = cfg_new_block(ctx, BK_normal);
	cfg_add_edge(fd, eval, then_block, EDGE_BRANCH);
	long then_end = node.op[1] != NONE ? cfg_build(ctx, node.op[1], then_block) : then_block;

	long else_end = NONE;
	if(node.op[2] != NONE) {
		long else_block = cfg_new_block(ctx, BK_normal);
		cfg_add_edge(fd, eval, else_block, 0);
		else_end = cfg_build(ctx, node.op[2], else_block);
	}

	ctx->branch_depth--;

	long join = cfg_new_block(ctx, BK_normal);
	cfg_add_edge(fd, then_end, join, EDGE_REGULAR);
	if(node.op[2] != NONE)
		cfg_add_edge(fd, else_end, join, EDGE_REGULAR);
	else
		cfg_add_edge(fd, eval, join, 0);

	return join;
}

////////////////////
// Loop body with its break and continue targets
static long cfg_build_loop_body(struct cfg_ctx *ctx, long body, long block, long break_to, long continue_to) {

	long saved_break = ctx->break_to, saved_continue = ctx->continue_to;

	ctx->break_to = break_to;
	ctx->continue_to = continue_to;
	ctx->loop_depth++;

	long end = body != NONE ? cfg_build(ctx, body, block) : block;

	ctx->loop_depth--;
	ctx->break_to = saved_break;
	ctx->continue_to = saved_continue;

	return end;
}

////////////////////
static long cfg_build_while(struct cfg_ctx *ctx, long idx, long cur) {

	struct function_data	*fd = ctx->fd;
	struct node		node = NODE(fd, idx);

	long head = cfg_new_eval_block(ctx, cur, BK_loop_eval, EDGE_LOOP);
	if(node.op[0] != NONE)
		cfg_append_node(ctx, head, node.op[0]);

	long exit = cfg_new_block(ctx, BK_normal);

	ctx->loop_depth++;
	long body_block = cfg_new_block(ctx, BK_normal);
	ctx->loop_depth--;
	cfg_add_edge(fd, head, body_block, EDGE_BRANCH);

	long end = cfg_build_loop_body(ctx, tree_get_body_child(fd, idx), body_block, exit, head);
	cfg_add_edge(fd, end, head, EDGE_REPEAT | EDGE_BACK);
	cfg_add_edge(fd, head, exit, 0);

	return exit;
}

////////////////////
static long cfg_build_do(struct cfg_ctx *ctx, long idx, long cur) {

	struct function_data	*fd = ctx->fd;
	struct node		node = NODE(fd, idx);

	ctx->loop_depth++;
	long body_block = cfg_new_block(ctx, BK_normal);
	long cond = cfg_new_block(ctx, BK_loop_eval);
	ctx->loop_depth--;
	long exit = cfg_new_block(ctx, BK_normal);

	cfg_add_edge(fd, cur, body_block, EDGE_REGULAR | EDGE_LOOP);

	long end = cfg_build_loop_body(ctx, tree_get_body_child(fd, idx), body_block, exit, cond);
	cfg_add_edge(fd, end, cond, EDGE_REGULAR);

	if(node.op[0] != NONE)
		cfg_append_node(ctx, cond, node.op[0]);

	cfg_add_edge(fd, cond, body_block, EDGE_BRANCH | EDGE_REPEAT | EDGE_BACK);
	cfg_add_edge(fd, cond, exit, 0);

	return exit;
}

////////////////////
static long cfg_build_for(struct cfg_ctx *ctx, long idx, long cur) {

	struct function_data	*fd = ctx->fd;
	struct node		node = NODE(fd, idx);

	if(node.op[0] != NONE) {
		cur = cfg_ensure_block(ctx, cur);
		cfg_append_node(ctx, cur, node.op[0]);
	}

	long head = cfg_new_eval_block(ctx, cur, BK_loop_eval, EDGE_LOOP);
	long body = tree_get_body_child(fd, idx);

	if(node.op[1] != NONE) {
		cfg_append_node(ctx, head, node.op[1]);
	}
	else {
		// No condition: the head's source is the for statement's first line, the loop node with no last node
		BLOCK(fd, head).first_node = idx;
		BLOCK(fd, head).has_source = 1;
	}

	ctx->loop_depth++;
	long body_block = cfg_new_block(ctx, BK_normal);
	long iter = cfg_new_block(ctx, BK_loop_iter);
	ctx->loop_depth--;
	long exit = cfg_new_block(ctx, BK_normal);

	if(node.op[2] != NONE)
		cfg_append_node(ctx, iter, node.op[2]);

	cfg_add_edge(fd, head, body_block, EDGE_BRANCH);

	long end = cfg_build_loop_body(ctx, body, body_block, exit, iter);
	cfg_add_edge(fd, end, iter, EDGE_REGULAR);
	cfg_add_edge(fd, iter, head, EDGE_REPEAT | EDGE_BACK);

	// for(;;) never takes the false side
	if(node.op[1] != NONE)
		cfg_add_edge(fd, head, exit, 0);

	return exit;
}

////////////////////
static long cfg_build_switch(struct cfg_ctx *ctx, long idx, long cur) {

	struct function_data	*fd = ctx->fd;
	struct node		node = NODE(fd, idx);

	long eval = cfg_new_eval_block(ctx, cur, BK_eval, 0);
	if(node.op[0] != NONE)
		cfg_append_node(ctx, eval, node.op[0]);

	long exit = cfg_new_block(ctx, BK_normal);

	long saved_break = ctx->break_to, saved_switch = ctx->switch_eval;
	int saved_default = ctx->has_default;

	ctx->break_to = exit;
	ctx->switch_eval = eval;
	ctx->has_default = 0;
	ctx->branch_depth++;

	// Code before the first case label is unreachable
	long body = tree_get_body_child(fd, idx);
	long end = body != NONE ? cfg_build(ctx, body, NONE) : NONE;
	cfg_add_edge(fd, end, exit, EDGE_REGULAR);

	if(!ctx->has_default)
		cfg_add_edge(fd, eval, exit, 0);

	ctx->branch_depth--;
	ctx->break_to = saved_break;
	ctx->switch_eval = saved_switch;
	ctx->has_default = saved_default;

	return exit;
}

////////////////////
// case and default: dispatched from the switch's eval block, falling through from the code above
static long cfg_build_case(struct cfg_ctx *ctx, long idx, long cur) {

	struct function_data	*fd = ctx->fd;
	struct node		node = NODE(fd, idx);
	int			is_default = node.kind == TK_default;

	long block = cfg_new_block(ctx, is_default ? BK_default : BK_case);
	cfg_add_edge(fd, ctx->switch_eval, block, EDGE_CASE);
	cfg_add_edge(fd, cur, block, EDGE_FALLTHROUGH);
	if(is_default)
		ctx->has_default = 1;

	// The block's source starts at the label: the case node, through its value until statements follow
	BLOCK(fd, block).first_node = idx;
	BLOCK(fd, block).last_node  = node.op[1] != NONE ? node.op[1] : node.op[0];
	BLOCK(fd, block).has_source = 1;

	long body = tree_get_body_child(fd, idx);

	return body != NONE ? cfg_build(ctx, body, block) : block;
}

////////////////////
// [Claude] 0.9.0 5d A block's statements in order
static long cfg_build_block(struct cfg_ctx *ctx, long idx, long cur) {

	struct function_data *fd = ctx->fd;

	for(long child = tree_first_child(fd, idx); child != NONE; child = tree_next_child(fd, idx, child))
		cur = cfg_build(ctx, child, cur);

	return cur;
}

////////////////////
// [Claude] 0.9.0 5d A label starts a block (gotos find it there); its statement follows in it
static long cfg_build_label(struct cfg_ctx *ctx, long idx, long cur) {

	struct function_data	*fd = ctx->fd;
	long			block = cfg_new_block(ctx, BK_normal);

	cfg_add_edge(fd, cur, block, EDGE_REGULAR);
	g_hash_table_insert(ctx->label_blocks, GINT_TO_POINTER(idx), GINT_TO_POINTER(block));

	long body = tree_get_body_child(fd, idx);

	return body != NONE ? cfg_build(ctx, body, block) : block;
}

////////////////////
// [Claude] 0.9.0 5d A jump: break, continue or return ends the block with an edge to its target (return marks its
// block); control does not continue
static long cfg_build_jump(struct cfg_ctx *ctx, long idx, long cur, long target, int edge) {

	struct function_data *fd = ctx->fd;

	cur = cfg_ensure_block(ctx, cur);
	cfg_append_node(ctx, cur, idx);
	if(edge == EDGE_RETURN && BLOCK(fd, cur).kind == BK_normal)
		BLOCK(fd, cur).kind = BK_return;

	cfg_add_edge(fd, cur, target, edge);

	return NONE;
}

////////////////////
// [Claude] 0.9.0 5d goto: its edge is added once every label has its block (the label node is op_a)
static long cfg_build_goto(struct cfg_ctx *ctx, long idx, long cur) {

	struct node *node = &NODE(ctx->fd, idx);

	cur = cfg_ensure_block(ctx, cur);
	cfg_append_node(ctx, cur, idx);

	long pending[3] = { cur, node->op[0], idx };

	g_array_append_vals(ctx->gotos, pending, 3);

	return NONE;
}

////////////////////
// [Claude] 0.9.0 5d Ordinary code (a declaration, asm, an expression, a computed goto's jump) in the current block;
// returns that block
static long cfg_build_code(struct cfg_ctx *ctx, long idx, long cur) {

	cur = cfg_ensure_block(ctx, cur);
	cfg_append_node(ctx, cur, idx);

	return cur;
}

////////////////////
// [Claude] 0.9.0 5d An attributed statement is a noop holding the statement: build that; any other noop is
// ordinary code
static long cfg_build_noop(struct cfg_ctx *ctx, long idx, long cur) {

	struct function_data	*fd = ctx->fd;
	long			body = tree_get_body_child(fd, idx);

	// [Claude] 0.9.0 step 6.2 a statement (kinds below 0x20), not an expression or another noop
	if(body != NONE && NODE(fd, body).kind < 0x20 && NODE(fd, body).kind != TK_noop)
		return cfg_build(ctx, body, cur);

	return cfg_build_code(ctx, idx, cur);
}

////////////////////
// Block for a statement node; returns the block that continues after it, NONE when control doesn't continue
// ([Claude] 0.9.0 5d a switch: every case hands the node to its cfg_build_<kind>)
static long cfg_build(struct cfg_ctx *ctx, long idx, long cur) {

	struct node *node = &NODE(ctx->fd, idx);

	switch(node->kind) {
		case TK_block:
			return cfg_build_block(ctx, idx, cur);

		case TK_label:
			return cfg_build_label(ctx, idx, cur);

		case TK_if:
			return cfg_build_if(ctx, idx, cur);

		case TK_while:
			return cfg_build_while(ctx, idx, cur);

		case TK_do:
			return cfg_build_do(ctx, idx, cur);

		case TK_for:
			return cfg_build_for(ctx, idx, cur);

		case TK_switch:
			return cfg_build_switch(ctx, idx, cur);

		case TK_case:
		case TK_case_range:
		case TK_default:
			return cfg_build_case(ctx, idx, cur);

		case TK_break:
			return cfg_build_jump(ctx, idx, cur, ctx->break_to, EDGE_BREAK);

		case TK_continue:
			return cfg_build_jump(ctx, idx, cur, ctx->continue_to, EDGE_CONTINUE);

		case TK_return:
			return cfg_build_jump(ctx, idx, cur, ctx->fd->exit, EDGE_RETURN);

		case TK_goto:
			return cfg_build_goto(ctx, idx, cur);

		case TK_goto_ind:
			cfg_build_code(ctx, idx, cur);
			return NONE;

		case TK_noop:
			return cfg_build_noop(ctx, idx, cur);

		default:
			// decl, asm, expr
			return cfg_build_code(ctx, idx, cur);
	}
}

////////////////////
// Remove empty pass-through blocks: no code, one regular out-edge
// The join blocks of an else-if ladder chain one after another, so paths would otherwise cross a run of them.
// Edges into a removed block go to where it led, keeping their own flags.
static void cfg_prune_empty_blocks(struct function_data *fd) {

	unsigned int	n_blocks = fd->blocks->len;
	long		forward[n_blocks];
	long		n_out[n_blocks];
	long		renumber[n_blocks];

	for(unsigned int i = 0; i < n_blocks; i++) {
		forward[i] = NONE;
		n_out[i] = 0;
	}
	for(unsigned int i = 0; i < fd->edges->len; i++)
		n_out[g_array_index(fd->edges, struct edge, i).origin]++;

	for(unsigned int i = 0; i < fd->edges->len; i++) {
		struct edge	*edge = &g_array_index(fd->edges, struct edge, i);
		struct block	*block = &BLOCK(fd, edge->origin);

		if(block->kind == BK_normal && block->first_node == NONE && !block->has_source
		   && n_out[edge->origin] == 1 && edge->flags == EDGE_REGULAR && edge->dest != edge->origin)
			forward[edge->origin] = edge->dest;
	}

	// Follow chains of removed blocks to the block that stays; a cycle of empty blocks keeps its first
	for(unsigned int i = 0; i < n_blocks; i++) {
		long		to = forward[i];
		unsigned int	steps = 0;

		while(to != NONE && forward[to] != NONE && steps++ < n_blocks)
			to = forward[to];

		if(to == (long) i || steps >= n_blocks)
			to = NONE;

		forward[i] = to;
	}

	// Kept blocks in their original order
	GArray *kept = g_array_new(FALSE, FALSE, sizeof(struct block));
	for(unsigned int i = 0; i < n_blocks; i++) {
		if(forward[i] != NONE) {
			renumber[i] = NONE;
			continue;
		}
		renumber[i] = kept->len;
		g_array_append_val(kept, BLOCK(fd, i));
	}

	GArray *edges = g_array_new(FALSE, FALSE, sizeof(struct edge));
	for(unsigned int i = 0; i < fd->edges->len; i++) {
		struct edge edge = g_array_index(fd->edges, struct edge, i);

		if(forward[edge.origin] != NONE)
			continue;

		if(forward[edge.dest] != NONE)
			edge.dest = forward[edge.dest];

		edge.origin = renumber[edge.origin];
		edge.dest   = renumber[edge.dest];
		g_array_append_val(edges, edge);
	}

	fd->entry = renumber[fd->entry];
	fd->exit  = renumber[fd->exit];

	g_array_free(fd->blocks, TRUE);
	g_array_free(fd->edges, TRUE);
	fd->blocks = kept;
	fd->edges = edges;

	return;
}

////////////////////
// Blocks and edges for a function whose tree is built; entry and exit blocks have no code
void cfg_build_function(struct function_data *fd) {

	if(fd->nodes->len == 0)
		return;

	struct cfg_ctx ctx = {
		.fd		= fd,
		.break_to	= NONE,
		.continue_to	= NONE,
		.switch_eval	= NONE,
		.label_blocks	= g_hash_table_new(g_direct_hash, g_direct_equal),
		.gotos		= g_array_new(FALSE, FALSE, sizeof(long))
	};

	fd->entry = cfg_new_block(&ctx, BK_f_entry);
	fd->exit  = cfg_new_block(&ctx, BK_f_exit);

	long first = cfg_new_block(&ctx, BK_normal);
	cfg_add_edge(fd, fd->entry, first, EDGE_REGULAR);

	long end = cfg_build(&ctx, 0, first);
	cfg_add_edge(fd, end, fd->exit, EDGE_REGULAR);

	// A goto to a label above it is a back edge ([Claude] 0.9.0 by node order, which is source order: nodes carry
	// no location)
	for(unsigned int i = 0; i < ctx.gotos->len; i += 3) {
		long from  = g_array_index(ctx.gotos, long, i);
		long label = g_array_index(ctx.gotos, long, i + 1);
		long jump  = g_array_index(ctx.gotos, long, i + 2);
		gpointer target;

		if(label != NONE && g_hash_table_lookup_extended(ctx.label_blocks, GINT_TO_POINTER(label), NULL, &target)) {
			int is_back = label < jump;
			cfg_add_edge(fd, from, GPOINTER_TO_INT(target), EDGE_GOTO | (is_back ? EDGE_BACK : 0));
		}
	}

	g_hash_table_destroy(ctx.label_blocks);
	g_array_free(ctx.gotos, TRUE);

	cfg_prune_empty_blocks(fd);

	return;
}
