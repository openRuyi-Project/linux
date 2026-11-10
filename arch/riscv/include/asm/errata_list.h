/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (C) 2021 Sifive.
 */
#ifndef ASM_ERRATA_LIST_H
#define ASM_ERRATA_LIST_H

#include <asm/csr.h>
#include <asm/insn-def.h>
#include <asm/hwcap.h>
#include <asm/vendorid_list.h>
#include <asm/errata_list_vendors.h>
#include <asm/vendor_extensions/mips.h>

#ifdef __ASSEMBLER__

#define ALT_INSN_FAULT(x)						\
ALTERNATIVE(__stringify(RISCV_PTR do_trap_insn_fault),			\
	    __stringify(RISCV_PTR sifive_cip_453_insn_fault_trp),	\
	    SIFIVE_VENDOR_ID, ERRATA_SIFIVE_CIP_453,			\
	    CONFIG_ERRATA_SIFIVE_CIP_453)

#define ALT_PAGE_FAULT(x)						\
ALTERNATIVE(__stringify(RISCV_PTR do_page_fault),			\
	    __stringify(RISCV_PTR sifive_cip_453_page_fault_trp),	\
	    SIFIVE_VENDOR_ID, ERRATA_SIFIVE_CIP_453,			\
	    CONFIG_ERRATA_SIFIVE_CIP_453)
#else /* !__ASSEMBLER__ */

#include <linux/cleanup.h>

#define ALT_SFENCE_VMA_ASID(asid)					\
asm(ALTERNATIVE("sfence.vma x0, %0", "sfence.vma", SIFIVE_VENDOR_ID,	\
		ERRATA_SIFIVE_CIP_1200, CONFIG_ERRATA_SIFIVE_CIP_1200)	\
		: : "r" (asid) : "memory")

#define ALT_SFENCE_VMA_ADDR(addr)					\
asm(ALTERNATIVE("sfence.vma %0", "sfence.vma", SIFIVE_VENDOR_ID,	\
		ERRATA_SIFIVE_CIP_1200, CONFIG_ERRATA_SIFIVE_CIP_1200)	\
		: : "r" (addr) : "memory")

#define ALT_SFENCE_VMA_ADDR_ASID(addr, asid)				\
asm(ALTERNATIVE("sfence.vma %0, %1", "sfence.vma", SIFIVE_VENDOR_ID,	\
		ERRATA_SIFIVE_CIP_1200, CONFIG_ERRATA_SIFIVE_CIP_1200)	\
		: : "r" (addr), "r" (asid) : "memory")

#define ALT_RISCV_PAUSE()					\
asm(ALTERNATIVE(	\
		RISCV_PAUSE, /* Original RISC‑V pause insn */	\
		MIPS_PAUSE, /* Replacement for MIPS P8700 */	\
		MIPS_VENDOR_ID, /* Vendor ID to match */	\
		ERRATA_MIPS_P8700_PAUSE_OPCODE, /* patch_id */	\
		CONFIG_ERRATA_MIPS_P8700_PAUSE_OPCODE)	\
	: /* no outputs */	\
	: /* no inputs */	\
	: "memory")

/* SpacemiT K3 A100 cores may not wake up from WRS.NTO, use WRS.STO */
#define ALT_WRS_NTO							\
	ALTERNATIVE(ZAWRS_WRS_NTO, ZAWRS_WRS_STO, SPACEMIT_VENDOR_ID,	\
		    ERRATA_SPACEMIT_WRS_NTO, CONFIG_ERRATA_SPACEMIT_WRS_NTO)

#define ALT_CMO_OP(_op, _start, _size, _cachesize)			\
asm volatile(ALTERNATIVE(						\
	__nops(5),							\
	"mv a0, %1\n\t"							\
	"j 2f\n\t"							\
	"3:\n\t"							\
	CBO_##_op(a0)							\
	"add a0, a0, %0\n\t"						\
	"2:\n\t"							\
	"bltu a0, %2, 3b\n\t",						\
	0, RISCV_ISA_EXT_ZICBOM, CONFIG_RISCV_ISA_ZICBOM)		\
	: : "r"(_cachesize),						\
	    "r"((unsigned long)(_start) & ~((_cachesize) - 1UL)),	\
	    "r"((unsigned long)(_start) + (_size))			\
	: "a0")

#define THEAD_C9XX_RV_IRQ_PMU			17
#define THEAD_C9XX_CSR_SCOUNTEROF		0x5c5

#ifdef CONFIG_ERRATA_PICOHEART_CBO_CLEAN

#include <linux/jump_label.h>

DECLARE_STATIC_KEY_FALSE(has_picoheart_cbo_clean_errata);

static inline bool riscv_has_picoheart_zicbom_errata(void)
{
	return static_branch_unlikely(&has_picoheart_cbo_clean_errata);
}

bool riscv_picoheart_illegal_insn_handler(struct pt_regs *regs);

#else /* !CONFIG_ERRATA_PICOHEART_CBO_CLEAN */

static inline bool riscv_has_picoheart_zicbom_errata(void) { return false; }
static inline bool riscv_picoheart_illegal_insn_handler(struct pt_regs *regs)
{
	return false;
}

#endif /* CONFIG_ERRATA_PICOHEART_CBO_CLEAN */

#ifdef CONFIG_ERRATA_PICOHEART_AMOCASQ

#define system_has_cmpxchg128 system_has_cmpxchg128
static __always_inline bool system_has_cmpxchg128(void)
{
	/* The vendor erratum overrides the standard Zacas alternative. */
	asm goto(ALTERNATIVE_2(
			"nop",
			"j %l[l_yes]",
			STANDARD_EXT, RISCV_ISA_EXT_ZACAS, 1,
			"nop",
			PICOHEART_VENDOR_ID, ERRATA_PICOHEART_AMOCASQ,
			CONFIG_ERRATA_PICOHEART_AMOCASQ)
		: : : : l_yes);

	return false;
l_yes:
	return true;
}

#endif /* CONFIG_ERRATA_PICOHEART_AMOCASQ */

/*
 * LR/SC backoff erratum
 *
 * Without the erratum, each hook is two NOPs. With it, the hook calls a
 * trampoline that takes the address in t1, returns through t0 and
 * preserves every other register. The call uses only t0, so t1 still
 * holds the address when the trampoline starts.
 */
void lrsc_backoff_enter(unsigned long addr);
void lrsc_backoff_exit(unsigned long addr);

#if defined(CONFIG_ERRATA_THEAD_LRSC_BACKOFF) && \
	!defined(NO_ALTERNATIVE) && !defined(BUILD_VDSO)
#define ALT_LRSC_BACKOFF(tramp, addr)					\
do {									\
	register unsigned long __a asm("t1") = (unsigned long)(addr);	\
									\
	asm volatile(ALTERNATIVE("nop\n\tnop",				\
				 "1: auipc t0, %%pcrel_hi(" #tramp ")\n\t"	\
				 "jalr t0, %%pcrel_lo(1b)(t0)",		\
				 THEAD_VENDOR_ID,			\
				 ERRATA_THEAD_LRSC_BACKOFF,		\
				 CONFIG_ERRATA_THEAD_LRSC_BACKOFF)	\
		     : : "r" (__a) : "t0", "memory");			\
} while (0)

static __always_inline unsigned long lrsc_backoff_begin(unsigned long addr)
{
	ALT_LRSC_BACKOFF(lrsc_backoff_enter_tramp, addr);
	return addr;
}

static __always_inline void lrsc_backoff_end(unsigned long addr)
{
	ALT_LRSC_BACKOFF(lrsc_backoff_exit_tramp, addr);
}
#else
static __always_inline unsigned long lrsc_backoff_begin(unsigned long addr)
{
	return addr;
}

static __always_inline void lrsc_backoff_end(unsigned long addr) {}
#endif

/*
 * Count the LR/SC sequence on @addr as in progress until the end of the
 * scope. Entry is delayed while many sequences on the same address hash
 * are in progress.
 */
DEFINE_CLASS(lrsc_backoff, unsigned long, lrsc_backoff_end(_T),
	     lrsc_backoff_begin(addr), unsigned long addr)

#define lrsc_backoff_guard(addr)	\
	CLASS(lrsc_backoff, __UNIQUE_ID(lrsc))((unsigned long)(addr))

#endif /* __ASSEMBLER__ */

#endif
