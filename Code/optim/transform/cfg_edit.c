#include "optim/transform/cfg_edit.h"

#include "optim/transform/ir_edit.h"

void cir_edit_make_branch(CirBlock *block, CirBlock *target) {
	CirInst *term = dq_back(block->insts);
	term->op = CIR_BR;
	term->result = NULL;
	term->a = NULL;
	term->b = NULL;
	term->type = NULL;
	term->false_block = NULL;
	term->true_block = target;
}

void cir_edit_set_true_target(CirInst *term, CirBlock *target) {
	term->true_block = target;
}

void cir_edit_set_false_target(CirInst *term, CirBlock *target) {
	term->false_block = target;
}
void cir_edit_erase_block(CirFunction *function, size_t index) {
	size_t count = dq_len(function->blocks);
	for(size_t i = index; i + 1 < count; ++i) {
		dq_at(function->blocks, i) = dq_at(function->blocks, i + 1);
	}
	(void)dq_pop_back(function->blocks);
}

void cir_edit_release_block_insts(CirBlock *block) {
	dq_foreach(block->insts, i) {
		CirInst *inst = dq_at(block->insts, i);
		if(inst->op == CIR_CALL) {
			dq_free_handle(inst->args);
		}
	}
	dq_free_handle(block->insts);
}

void cir_edit_merge_block_into(CirBlock *predecessor, CirBlock *block) {
	// Drop predecessor's unconditional branch, then append block's
	// instructions (including its terminator).
	cir_edit_erase_inst(predecessor, dq_len(predecessor->insts) - 1);
	dq_foreach(block->insts, i) {
		dq_push_back_handle(predecessor->insts,
							dq_at(block->insts, i));
	}
	// Instruction pointers moved; block's deque must not free call args.
	dq_free_handle(block->insts);
}
