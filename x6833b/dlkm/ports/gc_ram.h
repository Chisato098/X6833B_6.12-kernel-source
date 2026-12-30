/* SPDX-License-Identifier: GPL-2.0-only */
/* Virt-only in-memory query supplier. No platform notifier or UFS host. */
static struct device *ram_host;
static unsigned int writes, holds, failure, active, wear = 5;
module_param(writes, uint, 0400);
module_param(holds, uint, 0400);
module_param(failure, uint, 0600);
module_param(active, uint, 0600);
module_param(wear, uint, 0600);

static void put_power(struct device *power)
{
	WARN_ON(power != ram_host || !holds);
	WRITE_ONCE(holds, holds - 1);
}

static int begin_transfer(struct device **power)
{
	u32 fault = READ_ONCE(failure);

	if (!supported(fault == 1 ? 0 : GC_SKHYNIX, fault == 2 ? "B032" : GC_REVISION))
		return -EOPNOTSUPP;
	if (fault == 3)
		return -EAGAIN;
	*power = ram_host;
	WRITE_ONCE(holds, holds + 1);
	return 0;
}

static void end_transfer(void)
{
	WARN_ON(holds > 1);
}

static int attr_transfer(enum query_opcode op, enum attr_idn id, u32 *value)
{
	if (op == UPIU_QUERY_OPCODE_READ_ATTR && id == 0x13) {
		if (READ_ONCE(failure) == 4)
			return -EIO;
		*value = READ_ONCE(active);
		return 0;
	}
	if (op != UPIU_QUERY_OPCODE_WRITE_ATTR || id != 0x12 || *value > 1)
		return -EINVAL;
	if (READ_ONCE(failure) == 6)
		return -EIO;
	WRITE_ONCE(writes, writes + 1);
	WRITE_ONCE(active, *value);
	return 0;
}

static int read_health(u8 *health)
{
	u32 fault = READ_ONCE(failure);

	if (fault == 5)
		return -EBUSY;
	if (fault == 7)
		return -EIO;
	health[0] = fault == 8 ? 2 : 1;
	health[1] = READ_ONCE(wear);
	health[2] = fault == 9 ? 11 : 0;
	return 0;
}

static int ram_attach(void)
{
	int ret;

	if (!of_machine_is_compatible("linux,dummy-virt"))
		return -ENODEV;
	ram_host = root_device_register("gc-ram");
	if (IS_ERR(ram_host))
		return PTR_ERR(ram_host);
	ret = attach(ram_host, NULL);
	if (ret)
		root_device_unregister(ram_host);
	return ret;
}
