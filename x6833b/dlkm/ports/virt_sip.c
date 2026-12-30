// SPDX-License-Identifier: BSD-3-Clause
/* QEMU virt BL31 test peripheral. Never linked into the phone or its kernel. */
#include <common/debug.h>
#include <common/runtime_svc.h>
#include <lib/smccc.h>

#define SCP_DVFS 0xc2000232U
#define SPM 0xc2000507U
#define SCP_CONTROL 0xc2000528U
#define SPM_IRQ_SET 0xda020005U
#define VIRT_SPM_SPI (32U + 137U)

static const unsigned int vcore[] = {550000U, 600000U, 650000U, 725000U};
static unsigned int resources;
static unsigned int oscillator;
static unsigned int calibrations;
static unsigned int calibrated;
static unsigned int released;
static unsigned int spm_irq;

static uintptr_t virt_sip(uint32_t fid, u_register_t cmd, u_register_t arg,
			  u_register_t x3, u_register_t x4, void *cookie,
			  void *handle, u_register_t flags)
{
	if (!is_caller_non_secure(flags))
		SMC_RET1(handle, SMC_UNK);

	if (fid == SPM && cmd == SPM_IRQ_SET && arg == 1U && !x4) {
		if (x3 != VIRT_SPM_SPI || spm_irq)
			SMC_RET1(handle, SMC_UNK);
		spm_irq = x3;
		NOTICE("VIRT-SPM: IRQ %u armed\n", spm_irq);
		SMC_RET1(handle, 0);
	}
	if (x3 || x4)
		SMC_RET1(handle, SMC_UNK);
	if (fid == SCP_CONTROL && cmd == 3U && !arg && !released &&
	    calibrated && (resources & 1U)) {
		released = 1U;
		NOTICE("VIRT-SCP: release after calibration and 26M request\n");
		SMC_RET1(handle, 0);
	}
	if (fid != SCP_DVFS)
		SMC_RET1(handle, SMC_UNK);
	switch (cmd) {
	case 0:
		if (arg < ARRAY_SIZE(vcore))
			SMC_RET2(handle, 0, vcore[arg]);
		break;
	case 1:
		if (arg > 7U)
			break;
		resources = arg;
		SMC_RET1(handle, 0);
	case 2:
		if (arg || oscillator || calibrated)
			break;
		oscillator = 1U;
		SMC_RET1(handle, 0);
	case 3:
		if (arg || calibrated)
			break;
		calibrations += oscillator;
		oscillator = 0U;
		SMC_RET1(handle, 0);
	case 5:
		if (arg || oscillator || calibrations != 3U)
			break;
		calibrated = 1U;
		NOTICE("VIRT-SCP: three oscillator cycles\n");
		SMC_RET1(handle, 0);
	}
	SMC_RET1(handle, SMC_UNK);
}

DECLARE_RT_SVC(x6833b_virt, OEN_SIP_START, OEN_SIP_END, SMC_TYPE_FAST,
	       NULL, virt_sip);
