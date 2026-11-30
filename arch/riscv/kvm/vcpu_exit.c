// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2019 Western Digital Corporation or its affiliates.
 *
 * Authors:
 *     Anup Patel <anup.patel@wdc.com>
 */

#include <linux/kvm_host.h>
#include <asm/csr.h>
#include <asm/insn-def.h>
#include <asm/kvm_mmu.h>
#include <asm/kvm_nacl.h>
#include "trace.h"

/* HTINST values for implicit accesses of the VS-stage page table walk */
#define HTINST_PT_READ32	0x00002000
#define HTINST_PT_WRITE32	0x00002020
#define HTINST_PT_READ64	0x00003000
#define HTINST_PT_WRITE64	0x00003020

/* VS-stage PTE bits, independent of the host's memory type handling */
#define VS_PTE_V		BIT_ULL(0)
#define VS_PTE_R		BIT_ULL(1)
#define VS_PTE_X		BIT_ULL(3)
#define VS_PTE_PPN_SHIFT	10
#define VS_PTE_PPN		GENMASK_ULL(53, 10)
#define VS_PTE_N		BIT_ULL(63)

/*
 * Translate @gva with the guest's own VS-stage page table. The guest
 * physical addresses of the page table pages that were read are returned in
 * @tables, so that a fault on one of them can be recognised.
 */
static int gstage_gva_to_gpa(struct kvm_vcpu *vcpu, unsigned long gva,
			     gpa_t *gpa, gpa_t *tables, int *ntables)
{
	unsigned long vsatp = ncsr_read(CSR_VSATP);
	gpa_t table = (gpa_t)(vsatp & SATP_PPN) << PAGE_SHIFT;
	int level;
	u64 pte;

	*ntables = 0;
	switch (vsatp >> SATP_MODE_SHIFT) {
	case 0:
		*gpa = gva;
		return 0;
	case 8:
		level = 2;
		break;
	case 9:
		level = 3;
		break;
	case 10:
		level = 4;
		break;
	default:
		return -EINVAL;
	}

	for (; level >= 0; level--) {
		unsigned int shift = PAGE_SHIFT + 9 * level;
		gpa_t base;
		u64 mask;

		tables[(*ntables)++] = table;
		if (kvm_read_guest(vcpu->kvm, table + ((gva >> shift) & 0x1ff) * 8,
				   &pte, sizeof(pte)))
			return -EFAULT;
		if (!(pte & VS_PTE_V))
			return -ENOENT;

		base = ((pte & VS_PTE_PPN) >> VS_PTE_PPN_SHIFT) << PAGE_SHIFT;
		if (!(pte & (VS_PTE_R | VS_PTE_X))) {
			table = base;
			continue;
		}

		mask = BIT_ULL(shift) - 1;
		if (!level && (pte & VS_PTE_N))
			mask = SZ_64K - 1;
		*gpa = (base & ~mask) | (gva & mask);
		return 0;
	}
	return -ENOENT;
}

/*
 * On SpacemiT X100, a vector store that takes a guest-page fault while
 * another hart installs the G-stage leaf of the same page can report the
 * host physical address of the page in HTVAL. KVM then emulates the store
 * as MMIO, which fails, or handles the fault for an unrelated GPA.
 *
 * Do not trust HTVAL: translate STVAL with the guest's page table and use
 * that GPA, unless HTVAL points at one of the guest's page table pages (an
 * implicit access of the VS-stage walk) or the walk fails.
 */
static gpa_t gstage_check_fault_addr(struct kvm_vcpu *vcpu,
				     struct kvm_cpu_trap *trap,
				     gpa_t fault_addr)
{
	gpa_t gpa, tables[5];
	int i, n;

	switch (trap->htinst) {
	case HTINST_PT_READ32:
	case HTINST_PT_WRITE32:
	case HTINST_PT_READ64:
	case HTINST_PT_WRITE64:
		/* HTVAL is the address of a VS-stage PTE, not of the access. */
		return fault_addr;
	}

	if (gstage_gva_to_gpa(vcpu, trap->stval, &gpa, tables, &n))
		return fault_addr;

	for (i = 0; i < n; i++)
		if (tables[i] >> PAGE_SHIFT == fault_addr >> PAGE_SHIFT)
			return fault_addr;

	if (gpa >> PAGE_SHIFT != fault_addr >> PAGE_SHIFT)
		pr_warn_ratelimited("kvm: vcpu %d: guest-page fault scause 0x%lx stval 0x%lx htinst 0x%lx: HTVAL 0x%lx disagrees with the guest page table, using GPA 0x%llx\n",
				    vcpu->vcpu_id, trap->scause, trap->stval,
				    trap->htinst, trap->htval, gpa);
	return gpa;
}

static int gstage_page_fault(struct kvm_vcpu *vcpu, struct kvm_run *run,
			     struct kvm_cpu_trap *trap)
{
	struct kvm_gstage_mapping host_map;
	struct kvm_memory_slot *memslot;
	unsigned long hva;
	gpa_t fault_addr;
	bool writable;
	gfn_t gfn;
	int ret;

	fault_addr = ((gpa_t)trap->htval << 2) | (trap->stval & 0x3);
	if (static_branch_unlikely(&kvm_riscv_htval_unreliable))
		fault_addr = gstage_check_fault_addr(vcpu, trap, fault_addr);
	gfn = fault_addr >> PAGE_SHIFT;
	memslot = gfn_to_memslot(vcpu->kvm, gfn);
	hva = gfn_to_hva_memslot_prot(memslot, gfn, &writable);

	if (kvm_is_error_hva(hva) ||
	    (trap->scause == EXC_STORE_GUEST_PAGE_FAULT && !writable)) {
		switch (trap->scause) {
		case EXC_LOAD_GUEST_PAGE_FAULT:
			return kvm_riscv_vcpu_mmio_load(vcpu, run, trap,
							fault_addr,
							trap->htinst);
		case EXC_STORE_GUEST_PAGE_FAULT:
			return kvm_riscv_vcpu_mmio_store(vcpu, run, trap,
							 fault_addr,
							 trap->htinst);
		case EXC_INST_GUEST_PAGE_FAULT: {
			/*
			 * No memslot backs this GPA and an instruction fetch
			 * cannot be emulated as MMIO. On bare metal a fetch
			 * from an unbacked physical address raises an
			 * instruction access fault, so reflect that back to
			 * the guest.
			 */
			struct kvm_cpu_trap inst_trap = {
				.sepc	= trap->sepc,
				.scause	= EXC_INST_ACCESS,
				.stval	= trap->stval,
				.htval	= 0,
				.htinst	= 0,
			};

			kvm_riscv_vcpu_trap_redirect(vcpu, &inst_trap);
			return 1;
		}
		default:
			return -EOPNOTSUPP;
		};
	}

	ret = kvm_riscv_mmu_map(vcpu, memslot, fault_addr, hva,
				(trap->scause == EXC_STORE_GUEST_PAGE_FAULT) ? true : false,
				&host_map);
	if (ret < 0)
		return ret;

	return 1;
}

/**
 * kvm_riscv_vcpu_unpriv_read -- Read machine word from Guest memory
 *
 * @vcpu: The VCPU pointer
 * @read_insn: Flag representing whether we are reading instruction
 * @guest_addr: Guest address to read
 * @trap: Output pointer to trap details
 */
unsigned long kvm_riscv_vcpu_unpriv_read(struct kvm_vcpu *vcpu,
					 bool read_insn,
					 unsigned long guest_addr,
					 struct kvm_cpu_trap *trap)
{
	register unsigned long taddr asm("a0") = (unsigned long)trap;
	register unsigned long ttmp asm("a1");
	unsigned long flags, val, tmp, old_stvec, old_hstatus;

	local_irq_save(flags);

	old_hstatus = csr_swap(CSR_HSTATUS, vcpu->arch.guest_context.hstatus);
	old_stvec = csr_swap(CSR_STVEC, (ulong)&__kvm_riscv_unpriv_trap);

	if (read_insn) {
		/*
		 * HLVX.HU instruction
		 * 0110010 00011 rs1 100 rd 1110011
		 */
		asm volatile ("\n"
			".option push\n"
			".option norvc\n"
			"add %[ttmp], %[taddr], 0\n"
			HLVX_HU(%[val], %[addr])
			"andi %[tmp], %[val], 3\n"
			"addi %[tmp], %[tmp], -3\n"
			"bne %[tmp], zero, 2f\n"
			"addi %[addr], %[addr], 2\n"
			HLVX_HU(%[tmp], %[addr])
			"sll %[tmp], %[tmp], 16\n"
			"add %[val], %[val], %[tmp]\n"
			"2:\n"
			".option pop"
		: [val] "=&r" (val), [tmp] "=&r" (tmp),
		  [taddr] "+&r" (taddr), [ttmp] "+&r" (ttmp),
		  [addr] "+&r" (guest_addr) : : "memory");

		if (trap->scause == EXC_LOAD_PAGE_FAULT)
			trap->scause = EXC_INST_PAGE_FAULT;
	} else {
		/*
		 * HLV.D instruction
		 * 0110110 00000 rs1 100 rd 1110011
		 *
		 * HLV.W instruction
		 * 0110100 00000 rs1 100 rd 1110011
		 */
		asm volatile ("\n"
			".option push\n"
			".option norvc\n"
			"add %[ttmp], %[taddr], 0\n"
#ifdef CONFIG_64BIT
			HLV_D(%[val], %[addr])
#else
			HLV_W(%[val], %[addr])
#endif
			".option pop"
		: [val] "=&r" (val),
		  [taddr] "+&r" (taddr), [ttmp] "+&r" (ttmp)
		: [addr] "r" (guest_addr) : "memory");
	}

	csr_write(CSR_STVEC, old_stvec);
	csr_write(CSR_HSTATUS, old_hstatus);

	local_irq_restore(flags);

	return val;
}

/**
 * kvm_riscv_vcpu_trap_redirect -- Redirect trap to Guest
 *
 * @vcpu: The VCPU pointer
 * @trap: Trap details
 */
void kvm_riscv_vcpu_trap_redirect(struct kvm_vcpu *vcpu,
				  struct kvm_cpu_trap *trap)
{
	unsigned long vsstatus = ncsr_read(CSR_VSSTATUS);

	/* Change Guest SSTATUS.SPP bit */
	vsstatus &= ~SR_SPP;
	if (vcpu->arch.guest_context.sstatus & SR_SPP)
		vsstatus |= SR_SPP;

	/* Change Guest SSTATUS.SPIE bit */
	vsstatus &= ~SR_SPIE;
	if (vsstatus & SR_SIE)
		vsstatus |= SR_SPIE;

	/* Clear Guest SSTATUS.SIE bit */
	vsstatus &= ~SR_SIE;

	/* Change Guest SSTATUS.SPELP bit */
	if (vcpu->arch.cfg.henvcfg & ENVCFG_LPE) {
		vsstatus &= ~SR_SPELP;
		vsstatus |= vcpu->arch.guest_context.sstatus & SR_SPELP;
		vcpu->arch.guest_context.sstatus &= ~SR_SPELP;
	}

	/* Update Guest SSTATUS */
	ncsr_write(CSR_VSSTATUS, vsstatus);

	/* Update Guest SCAUSE, STVAL, and SEPC */
	ncsr_write(CSR_VSCAUSE, trap->scause);
	ncsr_write(CSR_VSTVAL, trap->stval);
	ncsr_write(CSR_VSEPC, trap->sepc);

	/* Set Guest PC to Guest exception vector */
	vcpu->arch.guest_context.sepc = ncsr_read(CSR_VSTVEC);

	/* Set Guest privilege mode to supervisor */
	vcpu->arch.guest_context.sstatus |= SR_SPP;
}

static inline int vcpu_redirect(struct kvm_vcpu *vcpu, struct kvm_cpu_trap *trap)
{
	int ret = -EFAULT;

	if (vcpu->arch.guest_context.hstatus & HSTATUS_SPV) {
		kvm_riscv_vcpu_trap_redirect(vcpu, trap);
		ret = 1;
	}
	return ret;
}

/*
 * Return > 0 to return to guest, < 0 on error, 0 (and set exit_reason) on
 * proper exit to userspace.
 */
int kvm_riscv_vcpu_exit(struct kvm_vcpu *vcpu, struct kvm_run *run,
			struct kvm_cpu_trap *trap)
{
	int ret;

	/* If we got host interrupt then do nothing */
	if (trap->scause & CAUSE_IRQ_FLAG)
		return 1;

	trace_kvm_vcpu_exit(vcpu->vcpu_id, trap->sepc, trap->scause,
			    trap->stval, trap->htval, trap->htinst);

	/* Handle guest traps */
	ret = -EFAULT;
	run->exit_reason = KVM_EXIT_UNKNOWN;
	switch (trap->scause) {
	case EXC_INST_ILLEGAL:
		kvm_riscv_vcpu_pmu_incr_fw(vcpu, SBI_PMU_FW_ILLEGAL_INSN);
		vcpu->stat.instr_illegal_exits++;
		ret = vcpu_redirect(vcpu, trap);
		break;
	case EXC_LOAD_MISALIGNED:
		kvm_riscv_vcpu_pmu_incr_fw(vcpu, SBI_PMU_FW_MISALIGNED_LOAD);
		vcpu->stat.load_misaligned_exits++;
		ret = vcpu_redirect(vcpu, trap);
		break;
	case EXC_STORE_MISALIGNED:
		kvm_riscv_vcpu_pmu_incr_fw(vcpu, SBI_PMU_FW_MISALIGNED_STORE);
		vcpu->stat.store_misaligned_exits++;
		ret = vcpu_redirect(vcpu, trap);
		break;
	case EXC_LOAD_ACCESS:
		kvm_riscv_vcpu_pmu_incr_fw(vcpu, SBI_PMU_FW_ACCESS_LOAD);
		vcpu->stat.load_access_exits++;
		ret = vcpu_redirect(vcpu, trap);
		break;
	case EXC_STORE_ACCESS:
		kvm_riscv_vcpu_pmu_incr_fw(vcpu, SBI_PMU_FW_ACCESS_STORE);
		vcpu->stat.store_access_exits++;
		ret = vcpu_redirect(vcpu, trap);
		break;
	case EXC_INST_ACCESS:
		ret = vcpu_redirect(vcpu, trap);
		break;
	case EXC_VIRTUAL_INST_FAULT:
		if (vcpu->arch.guest_context.hstatus & HSTATUS_SPV)
			ret = kvm_riscv_vcpu_virtual_insn(vcpu, run, trap);
		break;
	case EXC_INST_GUEST_PAGE_FAULT:
	case EXC_LOAD_GUEST_PAGE_FAULT:
	case EXC_STORE_GUEST_PAGE_FAULT:
		if (vcpu->arch.guest_context.hstatus & HSTATUS_SPV)
			ret = gstage_page_fault(vcpu, run, trap);
		break;
	case EXC_SUPERVISOR_SYSCALL:
		if (vcpu->arch.guest_context.hstatus & HSTATUS_SPV)
			ret = kvm_riscv_vcpu_sbi_ecall(vcpu, run);
		break;
	case EXC_BREAKPOINT:
		run->exit_reason = KVM_EXIT_DEBUG;
		ret = 0;
		break;
	case EXC_SOFTWARE_CHECK:
		if (vcpu->arch.cfg.henvcfg & (ENVCFG_LPE | ENVCFG_SSE))
			ret = vcpu_redirect(vcpu, trap);
		break;
	default:
		break;
	}

	/* Print details in-case of error */
	if (ret < 0 && ret != -EINTR) {
		kvm_err("VCPU exit error %d\n", ret);
		kvm_err("SEPC=0x%lx SSTATUS=0x%lx HSTATUS=0x%lx\n",
			vcpu->arch.guest_context.sepc,
			vcpu->arch.guest_context.sstatus,
			vcpu->arch.guest_context.hstatus);
		kvm_err("SCAUSE=0x%lx STVAL=0x%lx HTVAL=0x%lx HTINST=0x%lx\n",
			trap->scause, trap->stval, trap->htval, trap->htinst);
	}

	return ret;
}
