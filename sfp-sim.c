// SPDX-License-Identifier: GPL-2.0
/*
 * SFP module simulator
 *
 * Provides the control signals of an SFP cage as GPIOs. Module presence
 * follows the EEPROM on the referenced I2C bus, the other inputs are set from
 * userspace.
 *
 * Copyright (C) 2026 Josua Mayer <josua@solid-run.com>
 */

#include <linux/bitops.h>
#include <linux/gpio/driver.h>
#include <linux/i2c.h>
#include <linux/kstrtox.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/property.h>
#include <linux/sysfs.h>

#define SFP_SIM_EEPROM_ADDR 0x50

enum {
	SFP_SIM_MOD_DEF0,
	SFP_SIM_LOS,
	SFP_SIM_TX_FAULT,
	SFP_SIM_TX_DISABLE,
	SFP_SIM_NGPIO,
	/* tx-disable is driven by the host */
	SFP_SIM_TX_DISABLE_OUT = SFP_SIM_NGPIO,
};

struct sfp_sim {
	struct gpio_chip gc;
	struct i2c_adapter *i2c;
	unsigned long values;
};

static int sfp_sim_get_direction(struct gpio_chip *gc, unsigned int offset)
{
	struct sfp_sim *sim = gpiochip_get_data(gc);

	if (offset == SFP_SIM_TX_DISABLE &&
	    test_bit(SFP_SIM_TX_DISABLE_OUT, &sim->values))
		return GPIO_LINE_DIRECTION_OUT;

	return GPIO_LINE_DIRECTION_IN;
}

static int sfp_sim_direction_input(struct gpio_chip *gc, unsigned int offset)
{
	struct sfp_sim *sim = gpiochip_get_data(gc);

	if (offset == SFP_SIM_TX_DISABLE)
		clear_bit(SFP_SIM_TX_DISABLE_OUT, &sim->values);

	return 0;
}

static int sfp_sim_set(struct gpio_chip *gc, unsigned int offset, int value)
{
	struct sfp_sim *sim = gpiochip_get_data(gc);

	if (offset != SFP_SIM_TX_DISABLE)
		return -EINVAL;

	assign_bit(offset, &sim->values, value);

	return 0;
}

static int sfp_sim_direction_output(struct gpio_chip *gc, unsigned int offset,
				    int value)
{
	struct sfp_sim *sim = gpiochip_get_data(gc);
	int ret;

	ret = sfp_sim_set(gc, offset, value);
	if (!ret)
		set_bit(SFP_SIM_TX_DISABLE_OUT, &sim->values);

	return ret;
}

static int sfp_sim_get(struct gpio_chip *gc, unsigned int offset)
{
	struct sfp_sim *sim = gpiochip_get_data(gc);

	/* a module pulls mod-def0 low */
	if (offset == SFP_SIM_MOD_DEF0)
		return i2c_smbus_xfer(sim->i2c, SFP_SIM_EEPROM_ADDR, 0,
				      I2C_SMBUS_WRITE, 0, I2C_SMBUS_QUICK,
				      NULL) < 0;

	/* the cage pulls tx-disable high */
	if (offset == SFP_SIM_TX_DISABLE &&
	    !test_bit(SFP_SIM_TX_DISABLE_OUT, &sim->values))
		return 1;

	return test_bit(offset, &sim->values);
}

static ssize_t sfp_sim_show(struct device *dev, unsigned int offset, char *buf)
{
	struct sfp_sim *sim = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%d\n", sfp_sim_get(&sim->gc, offset));
}

static ssize_t sfp_sim_store(struct device *dev, unsigned int offset,
			     const char *buf, size_t count)
{
	struct sfp_sim *sim = dev_get_drvdata(dev);
	bool value;
	int ret;

	ret = kstrtobool(buf, &value);
	if (ret)
		return ret;

	assign_bit(offset, &sim->values, value);

	return count;
}

static ssize_t los_show(struct device *dev, struct device_attribute *attr,
			char *buf)
{
	return sfp_sim_show(dev, SFP_SIM_LOS, buf);
}

static ssize_t los_store(struct device *dev, struct device_attribute *attr,
			 const char *buf, size_t count)
{
	return sfp_sim_store(dev, SFP_SIM_LOS, buf, count);
}
static DEVICE_ATTR_RW(los);

static ssize_t tx_fault_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	return sfp_sim_show(dev, SFP_SIM_TX_FAULT, buf);
}

static ssize_t tx_fault_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	return sfp_sim_store(dev, SFP_SIM_TX_FAULT, buf, count);
}
static DEVICE_ATTR_RW(tx_fault);

static ssize_t tx_disable_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	return sfp_sim_show(dev, SFP_SIM_TX_DISABLE, buf);
}
static DEVICE_ATTR_RO(tx_disable);

static struct attribute *sfp_sim_attrs[] = {
	&dev_attr_los.attr,
	&dev_attr_tx_fault.attr,
	&dev_attr_tx_disable.attr,
	NULL
};
ATTRIBUTE_GROUPS(sfp_sim);

static void sfp_sim_put_adapter(void *data)
{
	i2c_put_adapter(data);
}

static int sfp_sim_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct fwnode_handle *fwnode;
	struct sfp_sim *sim;
	int ret;

	sim = devm_kzalloc(dev, sizeof(*sim), GFP_KERNEL);
	if (!sim)
		return -ENOMEM;

	fwnode = fwnode_find_reference(dev_fwnode(dev), "i2c-bus", 0);
	if (IS_ERR(fwnode))
		return dev_err_probe(dev, PTR_ERR(fwnode),
				     "missing 'i2c-bus' property\n");

	sim->i2c = i2c_get_adapter_by_fwnode(fwnode);
	fwnode_handle_put(fwnode);
	if (!sim->i2c)
		return -EPROBE_DEFER;

	ret = devm_add_action_or_reset(dev, sfp_sim_put_adapter, sim->i2c);
	if (ret)
		return ret;

	/* unbind before the driver of the bus */
	if (sim->i2c->dev.parent &&
	    !device_link_add(dev, sim->i2c->dev.parent,
			     DL_FLAG_AUTOREMOVE_CONSUMER))
		return -ENODEV;

	sim->gc.label = dev_name(dev);
	sim->gc.owner = THIS_MODULE;
	sim->gc.parent = dev;
	sim->gc.base = -1;
	sim->gc.ngpio = SFP_SIM_NGPIO;
	sim->gc.can_sleep = true;
	sim->gc.get_direction = sfp_sim_get_direction;
	sim->gc.direction_input = sfp_sim_direction_input;
	sim->gc.direction_output = sfp_sim_direction_output;
	sim->gc.get = sfp_sim_get;
	sim->gc.set = sfp_sim_set;

	platform_set_drvdata(pdev, sim);

	return devm_gpiochip_add_data(dev, &sim->gc, sim);
}

static const struct of_device_id sfp_sim_of_match[] = {
	{ .compatible = "sfp-simulator" },
	{ }
};
MODULE_DEVICE_TABLE(of, sfp_sim_of_match);

static struct platform_driver sfp_sim_driver = {
	.driver = {
		.name = "sfp-sim",
		.of_match_table = sfp_sim_of_match,
		.dev_groups = sfp_sim_groups,
	},
	.probe = sfp_sim_probe,
};
module_platform_driver(sfp_sim_driver);

MODULE_AUTHOR("Josua Mayer <josua@solid-run.com>");
MODULE_DESCRIPTION("SFP module simulator");
MODULE_LICENSE("GPL");
