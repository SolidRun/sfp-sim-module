// SPDX-License-Identifier: GPL-2.0
/*
 * I2C bus simulator
 *
 * A virtual I2C adapter. Transfers on it are delivered to the I2C target
 * backends (e.g. i2c-slave-eeprom) registered on the same adapter.
 *
 * Copyright (C) 2026 Josua Mayer <josua@solid-run.com>
 */

#include <linux/i2c.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/property.h>

#define I2C_SIM_NUM_ADDRS 128

struct i2c_sim {
	struct i2c_adapter adap;
	/* protected by the adapter bus lock */
	struct i2c_client *targets[I2C_SIM_NUM_ADDRS];
};

static void i2c_sim_read(struct i2c_client *target, struct i2c_msg *msg)
{
	u8 val;
	int i;

	if (!msg->len)
		return;

	i2c_slave_event(target, I2C_SLAVE_READ_REQUESTED, &msg->buf[0]);
	for (i = 1; i < msg->len; i++)
		i2c_slave_event(target, I2C_SLAVE_READ_PROCESSED, &msg->buf[i]);

	/* controllers fetch the next byte before the final NACK arrives */
	i2c_slave_event(target, I2C_SLAVE_READ_PROCESSED, &val);
}

static int i2c_sim_write(struct i2c_client *target, struct i2c_msg *msg)
{
	u8 val = 0;
	int i;

	if (i2c_slave_event(target, I2C_SLAVE_WRITE_REQUESTED, &val))
		return msg->len ? -EIO : 0;

	for (i = 0; i < msg->len; i++)
		if (i2c_slave_event(target, I2C_SLAVE_WRITE_RECEIVED,
				    &msg->buf[i]))
			return -EIO;

	return 0;
}

static int i2c_sim_xfer(struct i2c_adapter *adap, struct i2c_msg *msgs, int num)
{
	struct i2c_sim *sim = i2c_get_adapdata(adap);
	struct i2c_client *target = NULL, *next;
	int i, ret = 0;
	u8 val = 0;

	for (i = 0; i < num; i++) {
		struct i2c_msg *msg = &msgs[i];

		if (msg->flags & I2C_M_TEN || msg->addr >= I2C_SIM_NUM_ADDRS)
			next = NULL;
		else
			next = sim->targets[msg->addr];

		if (target && target != next)
			i2c_slave_event(target, I2C_SLAVE_STOP, &val);

		target = next;
		if (!target)
			return -ENXIO;

		if (msg->flags & I2C_M_RD)
			i2c_sim_read(target, msg);
		else
			ret = i2c_sim_write(target, msg);
		if (ret)
			break;
	}

	if (target)
		i2c_slave_event(target, I2C_SLAVE_STOP, &val);

	return ret ?: num;
}

static u32 i2c_sim_functionality(struct i2c_adapter *adap)
{
	return I2C_FUNC_I2C | I2C_FUNC_SMBUS_EMUL | I2C_FUNC_SLAVE;
}

static int i2c_sim_reg_target(struct i2c_client *target)
{
	struct i2c_sim *sim = i2c_get_adapdata(target->adapter);

	if (target->flags & I2C_CLIENT_TEN)
		return -EAFNOSUPPORT;

	if (sim->targets[target->addr])
		return -EBUSY;

	sim->targets[target->addr] = target;

	return 0;
}

static int i2c_sim_unreg_target(struct i2c_client *target)
{
	struct i2c_sim *sim = i2c_get_adapdata(target->adapter);

	sim->targets[target->addr] = NULL;

	return 0;
}

static const struct i2c_algorithm i2c_sim_algo = {
	.xfer = i2c_sim_xfer,
	.functionality = i2c_sim_functionality,
	.reg_target = i2c_sim_reg_target,
	.unreg_target = i2c_sim_unreg_target,
};

static int i2c_sim_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct i2c_sim *sim;

	sim = devm_kzalloc(dev, sizeof(*sim), GFP_KERNEL);
	if (!sim)
		return -ENOMEM;

	sim->adap.owner = THIS_MODULE;
	sim->adap.algo = &i2c_sim_algo;
	sim->adap.dev.parent = dev;
	device_set_node(&sim->adap.dev, dev_fwnode(dev));
	strscpy(sim->adap.name, "i2c-sim", sizeof(sim->adap.name));
	i2c_set_adapdata(&sim->adap, sim);

	return devm_i2c_add_adapter(dev, &sim->adap);
}

static const struct of_device_id i2c_sim_of_match[] = {
	{ .compatible = "i2c-simulator" },
	{ }
};
MODULE_DEVICE_TABLE(of, i2c_sim_of_match);

static struct platform_driver i2c_sim_driver = {
	.driver = {
		.name = "i2c-sim",
		.of_match_table = i2c_sim_of_match,
	},
	.probe = i2c_sim_probe,
};
module_platform_driver(i2c_sim_driver);

MODULE_AUTHOR("Josua Mayer <josua@solid-run.com>");
MODULE_DESCRIPTION("I2C bus simulator");
MODULE_LICENSE("GPL");
