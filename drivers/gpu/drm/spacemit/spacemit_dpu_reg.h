/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2025-2026 SpacemiT Co., Ltd.
 *
 * Saturn DPU register accessors.
 */

#ifndef _SPACEMIT_DPU_REG_H_
#define _SPACEMIT_DPU_REG_H_

#include <linux/bitfield.h>
#include <linux/io.h>

#include "dpu/saturn_regs/saturn_fields.h"
#include "spacemit_cmdlist.h"
#include "spacemit_crtc.h"

#define dpu_field_word(module_name, field)	(module_name##__##field##_WORD)
#define dpu_field_mask(module_name, field)	(module_name##__##field##_MASK)

/* MMIO field read: returns the field value shifted down to bit 0. */
#define dpu_read_reg(hwdev, module_name, module_base, field)		\
	FIELD_GET(dpu_field_mask(module_name, field),			\
		  readl((hwdev)->base + (module_base) +			\
			4 * dpu_field_word(module_name, field)))

/* MMIO raw 32-bit register read/write by word index within the block. */
static inline u32 dpu_read_word(const struct spacemit_hw_device *hwdev,
				u32 module_base, unsigned int word)
{
	return readl(hwdev->base + module_base + 4 * word);
}

static inline void dpu_write_reg_word(const struct spacemit_hw_device *hwdev,
				      u32 module_base, unsigned int word,
				      u32 data)
{
	writel(data, hwdev->base + module_base + 4 * word);
}

/*
 * Always a 32-bit access: an 8- or 16-bit store does not reach the register
 * file.
 */
static inline void __dpu_mmio_field_write(void __iomem *addr, u32 mask,
					  u32 data)
{
	if (mask == 0xffffffffU)
		writel(data, addr);
	else
		writel((readl(addr) & ~mask) | field_prep(mask, data), addr);
}

#define dpu_write_reg(hwdev, module_name, module_base, field, data)	\
	__dpu_mmio_field_write((hwdev)->base + (module_base) +		\
			       4 * dpu_field_word(module_name, field),	\
			       dpu_field_mask(module_name, field), data)

/* Field write into a register array element; the index is a runtime value. */
#define dpu_write_reg_arr(hwdev, module_name, module_base, arr, i, field, data) \
	__dpu_mmio_field_write((hwdev)->base + (module_base) +		\
			       4 * module_name##__##arr##__##field##_WORD(i), \
			       module_name##__##arr##__##field##_MASK, data)

/*
 * Unified CPU/cmdlist field write; a NULL cl_regs selects the direct MMIO path.
 */
static inline void __dpu_field_write(const struct spacemit_hw_device *hwdev,
				     u32 module_base, unsigned int word,
				     u32 mask, u32 data,
				     struct cmdlist_regs *cl_regs)
{
	if (cl_regs)
		cmdlist_write_reg(hwdev->base, module_base, word, mask, data,
				  cl_regs);
	else
		__dpu_mmio_field_write(hwdev->base + module_base + 4 * word,
				       mask, data);
}

#define _dpu_write_reg(hwdev, module_name, module_base, field, data, cl_regs, ...) \
	__dpu_field_write(hwdev, module_base,				\
			  dpu_field_word(module_name, field),		\
			  dpu_field_mask(module_name, field), data, cl_regs)

#define dpu_write(...) _dpu_write_reg(__VA_ARGS__, NULL)

/* Unified CPU/cmdlist raw-word write. */
static inline void dpu_write_word(const struct spacemit_hw_device *hwdev,
				  u32 module_base, unsigned int word, u32 data,
				  struct cmdlist_regs *cl_regs)
{
	if (cl_regs)
		cmdlist_write_word(module_base, word, data, cl_regs);
	else
		dpu_write_reg_word(hwdev, module_base, word, data);
}

#endif
