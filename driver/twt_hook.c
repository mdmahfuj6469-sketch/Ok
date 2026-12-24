// SPDX-License-Identifier: GPL-2.0
/*
 * Minimal arm64 inline-hook engine.
 *
 * The kernel is built with CONFIG_STRICT_KERNEL_RWX, so set_memory_rw() is not
 * usable on the kernel image mapping (it only accepts vmalloc areas).  We
 * therefore edit the physical page through a writable vmap() alias and flush
 * the instruction cache afterwards.
 *
 * The target function's first 16 bytes are replaced with an absolute branch
 * (ldr x16, [pc, #8]; br x16; .quad hook).  The original 4 instructions are
 * relocated into a vmalloc'd trampoline followed by an absolute branch back
 * to target+16.  x16/x17 are AAPCS64 intra-procedure scratch registers and
 * may be clobbered at function entry.
 */
#include "twt_internal.h"

void twt_sync_icache(void *start, size_t len)
{
	unsigned long addr = (unsigned long)start & ~63UL;
	unsigned long end = (unsigned long)start + len;

	while (addr < end) {
		asm volatile("dc cvau, %0" : : "r"(addr));
		addr += 64;
	}
	asm volatile("dsb ish" : : : "memory");
	addr = (unsigned long)start & ~63UL;
	while (addr < end) {
		asm volatile("ic ivau, %0" : : "r"(addr));
		addr += 64;
	}
	asm volatile("dsb ish\n\tisb" : : : "memory");
}

int twt_kernel_write(void *addr, const void *src, size_t len)
{
	unsigned long v = (unsigned long)addr;
	size_t done = 0;

	while (done < len) {
		unsigned long cur = v + done;
		unsigned long page_addr = cur & PAGE_MASK;
		size_t off = cur & ~PAGE_MASK;
		size_t n = len - done;
		phys_addr_t pa;
		struct page *pg;
		void *map;

		if (n > PAGE_SIZE - off)
			n = PAGE_SIZE - off;

		pa = __virt_to_phys((unsigned long)page_addr);
		pg = pfn_to_page(__phys_to_pfn(pa));
		if (!pg || !pfn_valid(page_to_pfn(pg)))
			return -EINVAL;

		map = vmap(&pg, 1, VM_MAP, PAGE_KERNEL);
		if (!map)
			return -ENOMEM;
		memcpy((u8 *)map + off, (const u8 *)src + done, n);
		vunmap(map);
		done += n;
	}
	return 0;
}

/* ldr x17, [pc, #8] ; br/blr x17 ; .quad dst */
static void emit_abs_branch(u32 *out, unsigned long dst, int link)
{
	out[0] = 0x58000000u | (2u << 5) | 17u;
	out[1] = link ? 0xD63F0220u : 0xD61F0220u;
	memcpy(&out[2], &dst, sizeof(dst));
}

static void emit_mov_imm(u32 *out, unsigned reg, u64 val)
{
	out[0] = 0xD2800000u | (u32)((val & 0xFFFFu) << 5) | reg;
	out[1] = 0xF2800000u | (1u << 21) | (u32)(((val >> 16) & 0xFFFFu) << 5) | reg;
	out[2] = 0xF2800000u | (2u << 21) | (u32)(((val >> 32) & 0xFFFFu) << 5) | reg;
	out[3] = 0xF2800000u | (3u << 21) | (u32)(((val >> 48) & 0xFFFFu) << 5) | reg;
}

/*
 * Relocate a single arm64 instruction that uses pc-relative addressing.
 * Returns the number of u32 slots written, or a negative errno.
 */
static int reloc_one(u32 insn, unsigned long pc, u32 *out)
{
	u32 top = insn & 0xFC000000u;

	/* B / BL */
	if (top == 0x14000000u || top == 0x94000000u) {
		s64 imm = (s64)(insn & 0x03FFFFFFu);
		unsigned long dst;

		if (imm & 0x02000000LL)
			imm |= ~0x03FFFFFFLL;
		dst = (unsigned long)((s64)pc + (imm << 2));
		emit_abs_branch(out, dst, top == 0x94000000u);
		return 4;
	}

	/* ADR / ADRP */
	if ((insn & 0x9F000000u) == 0x10000000u ||
	    (insn & 0x9F000000u) == 0x90000000u) {
		u32 rd = insn & 31u;
		s64 imm = (s64)((((insn >> 5) & 0x7FFFFu) << 2) |
				((insn >> 29) & 3u));
		unsigned long dst;

		if (imm & (1LL << 20))
			imm |= ~((1LL << 21) - 1);
		if ((insn & 0x9F000000u) == 0x90000000u)
			dst = (pc & ~0xFFFUL) + ((unsigned long)imm << 12);
		else
			dst = (unsigned long)((s64)pc + imm);
		emit_mov_imm(out, rd, dst);
		return 4;
	}

	/* LDR (literal) 32/64-bit */
	if ((insn & 0x3F000000u) == 0x18000000u) {
		u32 opc = insn >> 30;
		u32 rt = insn & 31u;
		s64 imm = (s64)((insn >> 5) & 0x7FFFFu);
		unsigned long dst;

		if (imm & 0x40000LL)
			imm |= ~0x7FFFFLL;
		dst = (unsigned long)((s64)pc + (imm << 2));
		emit_mov_imm(out, 17, dst);
		if (opc == 0)
			out[4] = 0xB9400000u | (17u << 5) | rt; /* ldr wRt,[x17] */
		else if (opc == 1)
			out[4] = 0xF9400000u | (17u << 5) | rt; /* ldr xRt,[x17] */
		else
			return -EOPNOTSUPP;
		return 5;
	}

	/* B.cond */
	if ((insn & 0xFF000000u) == 0x54000000u)
		return -EOPNOTSUPP;
	/* CBZ / CBNZ */
	if ((insn & 0x7E000000u) == 0x34000000u)
		return -EOPNOTSUPP;
	/* TBZ / TBNZ */
	if ((insn & 0x7E000000u) == 0x36000000u)
		return -EOPNOTSUPP;

	out[0] = insn;
	return 1;
}

int twt_hook_install(struct twt_hook *h, unsigned long target, void *replace)
{
	u32 saved[4], patch[4];
	u32 *tp;
	int i;

	if (!h || !target || !replace)
		return -EINVAL;
	if (h->installed)
		return -EBUSY;

	if (target & 3)
		return -EINVAL;

	memcpy(saved, (const void *)target, sizeof(saved));

	h->tramp = vmalloc(PAGE_SIZE);
	if (!h->tramp)
		return -ENOMEM;
	memset(h->tramp, 0, PAGE_SIZE);

	tp = (u32 *)h->tramp;
	for (i = 0; i < 4; i++) {
		int n = reloc_one(saved[i], target + 4 * i, tp);

		if (n < 0) {
			vfree(h->tramp);
			h->tramp = NULL;
			return n;
		}
		tp += n;
	}
	emit_abs_branch(tp, target + sizeof(saved), 0);
	tp += 4;

	if (set_memory_x((unsigned long)h->tramp, 1))
		; /* page may already be executable */
	twt_sync_icache(h->tramp, (size_t)((u8 *)tp - (u8 *)h->tramp));

	emit_abs_branch(patch, (unsigned long)replace, 0);
	if (twt_kernel_write((void *)target, patch, sizeof(patch)) < 0) {
		vfree(h->tramp);
		h->tramp = NULL;
		return -EIO;
	}
	twt_sync_icache((void *)target, sizeof(patch));

	memcpy(h->saved, saved, sizeof(saved));
	h->target = target;
	h->replace = replace;
	h->installed = 1;
	return 0;
}

void twt_hook_remove(struct twt_hook *h)
{
	if (!h || !h->installed)
		return;

	twt_kernel_write((void *)h->target, h->saved, sizeof(h->saved));
	twt_sync_icache((void *)h->target, sizeof(h->saved));
	if (h->tramp) {
		vfree(h->tramp);
		h->tramp = NULL;
	}
	h->installed = 0;
}

/*
 * Call an arbitrary function pointer with 2 / 4 arguments without going through
 * a compiler-generated indirect call (which would trip cross-DSO CFI checks
 * for trampolines living in vmalloc memory).
 */
#define TWT_BLR_CLOB                                               \
	"x4", "x5", "x6", "x7", "x8", "x10", "x11", "x12", "x13", \
	"x14", "x15", "x16", "x17", "x30", "cc", "memory"

long twt_blr2(void *fn, unsigned long a0, unsigned long a1)
{
	register unsigned long x0 asm("x0") = a0;
	register unsigned long x1 asm("x1") = a1;
	register unsigned long x9 asm("x9") = (unsigned long)fn;

	asm volatile("blr x9"
		     : "+r"(x0)
		     : "r"(x1), "r"(x9)
		     : TWT_BLR_CLOB);
	return (long)x0;
}

long twt_blr4(void *fn, unsigned long a0, unsigned long a1,
	      unsigned long a2, unsigned long a3)
{
	register unsigned long x0 asm("x0") = a0;
	register unsigned long x1 asm("x1") = a1;
	register unsigned long x2 asm("x2") = a2;
	register unsigned long x3 asm("x3") = a3;
	register unsigned long x9 asm("x9") = (unsigned long)fn;

	asm volatile("blr x9"
		     : "+r"(x0)
		     : "r"(x1), "r"(x2), "r"(x3), "r"(x9)
		     : TWT_BLR_CLOB);
	return (long)x0;
}
