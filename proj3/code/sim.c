#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <stdbool.h>

#define MEM_WORDS 2048
#define NUM_REGS 32
#define EMPTY_PC 0xffffffffu
#define BTB_SIZE 256

enum {
	OP_NOP = 0x00, OP_ADD = 0x02, OP_ADDI = 0x03, OP_SUB = 0x04, OP_SUBI = 0x05,
	OP_MUL = 0x06, OP_MULI = 0x07, OP_DIV = 0x08, OP_DIVI = 0x09,
	OP_LD = 0x0B, OP_ST = 0x0D, OP_EXIT = 0x0E, OP_MOV = 0x11,
	OP_B = 0x13, OP_CBZ = 0x15, OP_CBNZ = 0x17, OP_CBNEG = 0x19
};

static const struct {int op; const char *name;} report_order[] = {
	{OP_ADD, "ADD"}, {OP_ADDI, "ADDI"}, {OP_SUB, "SUB"},
	{OP_SUBI, "SUBI"}, {OP_MUL, "MUL"}, {OP_MULI, "MULI"},
	{OP_DIV, "DIV"}, {OP_DIVI, "DIVI"}, {OP_LD, "LD"},
	{OP_ST, "ST"}, {OP_EXIT, "EXIT"}, {OP_MOV, "MOV"},
	{OP_B, "B"}, {OP_CBZ, "CBZ"}, {OP_CBNZ, "CBNZ"},
	{OP_CBNEG, "CBNEG"},
};

typedef struct {
	uint32_t pc;
	uint32_t word;
	int valid;
	int pred_taken;
	uint32_t pred_next;
} IfDr;

typedef struct {
	uint32_t pc;
	int op;
	int dest, src1, src2;
	int32_t imm;
	int32_t v1, v2;
	int32_t result;
	uint32_t addr;
	uint32_t target;
	int taken;
	int pred_taken;
	uint32_t pred_next;
} Latch;

typedef struct {
	int valid;
	uint32_t tag;
	uint32_t target;
	int ctr;
} BtbEntry;

static uint32_t mem[MEM_WORDS];
static int32_t regs[NUM_REGS];
static long counts[256];
static BtbEntry btb[BTB_SIZE];

static int32_t add32(int32_t a, int32_t b) {
	return (int32_t)((uint32_t)a + (uint32_t)b);
}
static int32_t sub32(int32_t a, int32_t b) {
	return (int32_t)((uint32_t)a - (uint32_t)b);
}
static int32_t mul32(int32_t a, int32_t b) {
	return (int32_t)((uint32_t)a * (uint32_t)b);
}
static int32_t div32(int32_t a, int32_t b) {
	if (b == 0) return 0;
	if (b == -1) return sub32(0, a);
	return a / b;
}

static Latch empty_latch(void) {
	Latch empty;
	memset(&empty, 0, sizeof empty);
	empty.pc = EMPTY_PC;
	empty.op = OP_NOP;
	empty.dest = -1;
	empty.src1 = -1;
       	empty.src2 = -1;
	return empty;
}

void load_memory(const char *path) {
	FILE *f = fopen(path, "r");
	unsigned long long a, v;
	if (!f) {
		perror("Can't open file!"); 
		exit(1);
	}
	while (fscanf(f, "%llx %llx", &a, &v) == 2) {
		if ((a & 3) == 0 && (a >> 2) < MEM_WORDS)
			mem[a >> 2] = (uint32_t)v;
	}
	fclose(f);
}

static uint32_t fetch_word(uint32_t address) {
	uint32_t index = address >> 2;
	return index < MEM_WORDS ? mem[index] : 0;
}

static void predict(uint32_t pc, int *taken, uint32_t *next) {
	BtbEntry *e = &btb[(pc >> 2) % BTB_SIZE];
	if (e->valid && e->tag == pc && e->ctr >= 2) {
		*taken = 1;
		*next = e->target;
	} else {
		*taken = 0;
		*next = pc + 4;
	}
}

static void train(uint32_t pc, int taken, uint32_t target) {
	BtbEntry *e = &btb[(pc >> 2) % BTB_SIZE];
	int hit = e->valid && e->tag == pc;
	if (taken) {
		if (hit) {
			if (e->ctr < 3) e->ctr++;
			e->target = target;
		} else {
			e->valid = 1;
			e->tag = pc;
			e->target = target;
			e->ctr = 2;
		}
	} else if (hit && e->ctr > 0) {
		e->ctr--;
	}
}

static void forget(uint32_t pc) {
	BtbEntry *e = &btb[(pc >> 2) % BTB_SIZE];
	if (e->valid && e->tag == pc) e->valid = 0;
}

static Latch decode_word(uint32_t pc, uint32_t w) {
	Latch decode = empty_latch();
	unsigned b1, b2, b3, b4; 
	b1 = (w >> 24) & 0xff;
	b2 = (w >> 16) & 0xff;
	b3 = (w >> 8) & 0xff;
	b4 = w & 0xff;

	decode.pc = pc;
	decode.op = (int)b1;
	switch (b1) {
		case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV:
			decode.dest = b2 & 31; decode.src1 = b3 & 31; decode.src2 = b4 & 31;
			break;
		case OP_ADDI: case OP_SUBI: case OP_MULI: case OP_DIVI: case OP_LD:
			decode.dest = b2 & 31; decode.src1 = b3 & 31; decode.imm = (int8_t)b4;
			break;
		case OP_ST:
			decode.src1 = b3 & 31; decode.src2 = b2 & 31; decode.imm = (int8_t)b4;
			break;
		case OP_MOV:
			decode.dest = b2 & 31; decode.imm = (int16_t)((b3 << 8) | b4);
			break;
		case OP_B:
			decode.imm = (int16_t)((b3 << 8) | b4);
			break;
		case OP_CBZ: case OP_CBNZ: case OP_CBNEG:
			decode.src1 = b2 & 31; decode.imm = (int16_t)((b3 << 8) | b4);
			break;
		case OP_EXIT:
			break;
		default:
			decode.op = OP_NOP;
			break;
	}
	return decode;

}

bool is_branch(uint32_t op) {
	switch (op) {
		case OP_B: case OP_CBZ: case OP_CBNZ: case OP_CBNEG:
			return true;
		default:
			return false;
	}
}

static bool result_ready(const Latch *l, int stage) {
	if (stage == 2) return true;
	if (l->op == OP_LD) return false;
	if (stage == 1) return true;
	switch (l->op) {
		case OP_ADD: case OP_ADDI: case OP_SUB: case OP_SUBI: case OP_MOV:
			return true;
		default:
			return false;
	}
}

static void ex1_stage(Latch *l) {
	switch (l->op) {
		case OP_ADD: l->result = add32(l->v1, l->v2); break;
		case OP_ADDI: l->result = add32(l->v1, l->imm); break;
		case OP_SUB: l->result = sub32(l->v1, l->v2); break;
		case OP_SUBI: l->result = sub32(l->v1, l->imm); break;
		case OP_MOV: l->result = l->imm; break;
		case OP_LD: case OP_ST:
			     l->addr = (uint32_t)add32(l->v1, l->imm);
			     break;
		case OP_B: l->target = l->pc + 4u * (uint32_t)l->imm; l->taken = 1; break;
		case OP_CBZ: l->target = l->pc + 4u * (uint32_t)l->imm; l->taken = (l->v1 == 0); break;
		case OP_CBNZ: l->target = l->pc + 4u * (uint32_t)l->imm; l->taken = (l->v1 != 0); break;
		case OP_CBNEG: l->target = l->pc + 4u * (uint32_t)l->imm; l->taken = (l->v1 < 0); break;
		default:
			     break;
	}
}

static void ex2_stage(Latch *l) {
	switch (l->op) {
		case OP_MUL: l->result = mul32(l->v1, l->v2); break;
		case OP_MULI: l->result = mul32(l->v1, l->imm); break;
		case OP_DIV: l->result = div32(l->v1, l->v2); break;
		case OP_DIVI: l->result = div32(l->v1, l->imm); break;
		default:
			       break;
	}
}

static void mem_stage(Latch *l) {
	uint32_t index = l->addr >> 2;
	if (l->op == OP_LD) {
		l->result = (int32_t)(index < MEM_WORDS ? mem[index]: 0);
	} else if (l->op == OP_ST) {
		if (index < MEM_WORDS) mem[index] = (uint32_t)l->v2;
	}
}



int main(int argc,char **argv) {
	static const char *stage_name[2] = {"ex2", "mem"};
	uint32_t pc = 0;
	IfDr d = {EMPTY_PC, 0, 0};
	Latch e1 = empty_latch(), e2 = empty_latch(), m = empty_latch(), w = empty_latch();
	long total = 0, cycles = 0;
	long cycle;

	if (argc != 2) {
		fprintf(stderr, "usage: %s <initial-memory-file\n", argv[0]);
		return 1;
	}
	load_memory(argv[1]);

	printf("== cycle |    fetch |   decode |  exec1   |  exec2   |   memory | writeBack|\n");
	printf("== ------+----------+----------+----------+----------+----------+----------|\n");

	for (cycle = 0; ; cycle++) {
		const Latch *prod[3];
		int hz_reg = -1, hz_stage = -1, stall = 0, squash = 0, i, k;
		int srcs[2];
		int32_t vals[2];
		uint32_t actual_next = 0;

		printf("== %5ld | %8x | %8x | %8x | %8x | %8x | %8x |\n", cycle, pc, d.valid ? d.pc: EMPTY_PC, e1.pc, e2.pc, m.pc, w.pc);

		// WB
		if (w.dest >= 0) regs[w.dest] = w.result;
		if (w.op != OP_NOP) {counts[w.op]++; total++;}
		if (w.op == OP_EXIT) {cycles = cycle + 1; break; }

		// EX1
		prod[0] = &e2; prod[1] = &m; prod[2] = &w;
		srcs[0] = e1.src1; srcs[1] = e1.src2;
		for (i = 0; i < 2; i++) {
			vals[i] = 0;
			if (srcs[i] < 0) continue;
			for (k = 0; k < 3; k++) {
				if (prod[k]->dest == srcs[i]) break;
			}
			if (k == 3) {
				vals[i] = regs[srcs[i]];
			} else if (result_ready(prod[k], k)) {
				vals[i] = prod[k]->result;
			} else if (hz_reg < 0) {
				hz_reg = srcs[i]; hz_stage = k;
			}
		}
		stall = (hz_reg >= 0);

		if (stall) {
			printf("Data hazard... register X%d will be written by the instruction in the %s stage\n", hz_reg, stage_name[hz_stage]);
		} else {
			e1.v1 = vals[0]; e1.v2 = vals[1];
			ex1_stage(&e1);
			if (is_branch(e1.op)) {
				actual_next = e1.taken ? e1.target: e1.pc + 4;
				squash = (actual_next != e1.pred_next);
				train(e1.pc, e1.taken, e1.target);
			} else if (e1.pred_taken) {
				actual_next = e1.pc + 4;
				squash = 1;
				forget(e1.pc);
			}

			if (squash) {printf("Control hazard... squashing ID, and EX1 and resetting PC\n");}
		}
		
		ex2_stage(&e2);
		mem_stage(&m);

		// Advance
		w = m;
		m = e2;
		if (stall) {
			e2 = empty_latch();
			e2.pc = e1.pc;
		} else if (squash) {
			e2 = e1;
			e1 = empty_latch();
			d.valid = 0; d.pc = EMPTY_PC; d.pred_taken = 0;
			pc = actual_next;
		} else {
			Latch d1 = d.valid ? decode_word(d.pc, d.word): empty_latch();
			d1.pred_taken = d.valid ? d.pred_taken: 0;
			d1.pred_next = d.pred_next;
			e2 = e1;
			e1 = d1;
			d.pc = pc; d.word = fetch_word(pc); d.valid = 1;
			predict(pc, &d.pred_taken, &d.pred_next);
			pc = d.pred_next;
		}
	}

	printf("=== Simulation Reports ===\n");
	printf("Non-Zero Registers....\n");
	
	int reg;
	for (reg = 0; reg < NUM_REGS; reg++) {
		if (regs[reg] != 0) {printf("  X%d = %d\n", reg, regs[reg]);}
	}

	printf("Instruction Count Report...\n");
	printf("   OPCODE - CNT\n");

	size_t n;
	for (n = 0; n < sizeof report_order / sizeof report_order[0]; n++) {
		if (counts[report_order[n].op] > 0) {
			printf("%9s - %3ld\n", report_order[n].name, counts[report_order[n].op]);
		}
	}

	printf("\nTotal Instructions=%ld Cycles=%ld IPC=%5.2f\n",
			total, cycles, cycles ? (double)total / (double)cycles: 0.0);
	return 0;


}
