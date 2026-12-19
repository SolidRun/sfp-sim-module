// SPDX-License-Identifier: GPL-2.0
/*
 * SFP simulator overlay manager
 *
 * Applies and removes device-tree overlays at runtime, and re-probes the SFP
 * cages they change.
 *
 * Copyright (C) 2026 Josua Mayer <josua@solid-run.com>
 */

#include <linux/device.h>
#include <linux/device/faux.h>
#include <linux/firmware.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/sysfs.h>

#define SFP_SIM_OVERLAY_MAX_CAGES 32

struct sfp_sim_overlay {
	struct list_head list;
	char *name;
	int ovcs_id;
	struct device_node *cages[SFP_SIM_OVERLAY_MAX_CAGES];
	unsigned int num_cages;
};

static struct faux_device *sfp_sim_overlay_dev;
static DEFINE_MUTEX(sfp_sim_overlay_lock);
static LIST_HEAD(sfp_sim_overlays);
/* overlay being applied, for the notifier */
static struct sfp_sim_overlay *sfp_sim_overlay_applying;

static int sfp_sim_overlay_notify(struct notifier_block *nb,
				  unsigned long action, void *arg)
{
	struct sfp_sim_overlay *ov = sfp_sim_overlay_applying;
	struct of_reconfig_data *rd = arg;
	unsigned int i;

	if (!ov || !of_device_is_compatible(rd->dn, "sff,sfp"))
		return NOTIFY_OK;

	if (action != OF_RECONFIG_ADD_PROPERTY &&
	    action != OF_RECONFIG_UPDATE_PROPERTY)
		return NOTIFY_OK;

	for (i = 0; i < ov->num_cages; i++)
		if (ov->cages[i] == rd->dn)
			return NOTIFY_OK;

	if (ov->num_cages == SFP_SIM_OVERLAY_MAX_CAGES) {
		dev_warn(&sfp_sim_overlay_dev->dev,
			 "%s: too many cages, not probing %pOF\n", ov->name,
			 rd->dn);
		return NOTIFY_OK;
	}

	ov->cages[ov->num_cages++] = of_node_get(rd->dn);

	return NOTIFY_OK;
}

static struct notifier_block sfp_sim_overlay_nb = {
	.notifier_call = sfp_sim_overlay_notify,
};

static void sfp_sim_overlay_unbind_cages(struct sfp_sim_overlay *ov)
{
	struct platform_device *pdev;
	unsigned int i;

	for (i = 0; i < ov->num_cages; i++) {
		pdev = of_find_device_by_node(ov->cages[i]);
		if (!pdev)
			continue;

		device_release_driver(&pdev->dev);
		platform_device_put(pdev);
	}
}

static void sfp_sim_overlay_probe_cages(struct sfp_sim_overlay *ov)
{
	struct platform_device *pdev;
	unsigned int i;

	for (i = 0; i < ov->num_cages; i++) {
		pdev = of_find_device_by_node(ov->cages[i]);
		if (!pdev)
			continue;

		if (device_reprobe(&pdev->dev))
			dev_warn(&pdev->dev, "failed to probe\n");
		platform_device_put(pdev);
	}
}

static void sfp_sim_overlay_free(struct sfp_sim_overlay *ov)
{
	unsigned int i;

	for (i = 0; i < ov->num_cages; i++)
		of_node_put(ov->cages[i]);
	kfree(ov->name);
	kfree(ov);
}

static struct sfp_sim_overlay *sfp_sim_overlay_find(const char *name)
{
	struct sfp_sim_overlay *ov;

	list_for_each_entry(ov, &sfp_sim_overlays, list)
		if (!strcmp(ov->name, name))
			return ov;

	return NULL;
}

static int sfp_sim_overlay_apply(struct device *dev, const char *name)
{
	const struct firmware *fw;
	struct sfp_sim_overlay *ov;
	char *path;
	int ret;

	if (sfp_sim_overlay_find(name))
		return -EEXIST;

	ov = kzalloc_obj(*ov);
	if (!ov)
		return -ENOMEM;

	ov->name = kstrdup(name, GFP_KERNEL);
	path = kasprintf(GFP_KERNEL, "sfp-sim/%s.dtbo", name);
	if (!ov->name || !path) {
		ret = -ENOMEM;
		goto err_free;
	}

	ret = request_firmware(&fw, path, dev);
	if (ret)
		goto err_free;

	sfp_sim_overlay_applying = ov;
	ret = of_overlay_fdt_apply(fw->data, fw->size, &ov->ovcs_id, NULL);
	sfp_sim_overlay_applying = NULL;
	release_firmware(fw);
	if (ret) {
		of_overlay_remove(&ov->ovcs_id);
		goto err_free;
	}

	sfp_sim_overlay_probe_cages(ov);
	list_add_tail(&ov->list, &sfp_sim_overlays);
	kfree(path);

	return 0;

err_free:
	kfree(path);
	sfp_sim_overlay_free(ov);

	return ret;
}

static int sfp_sim_overlay_remove(struct sfp_sim_overlay *ov)
{
	int ret;

	/* the cages hold the resources that the overlay removes */
	sfp_sim_overlay_unbind_cages(ov);
	ret = of_overlay_remove(&ov->ovcs_id);
	sfp_sim_overlay_probe_cages(ov);
	if (ret)
		return ret;

	list_del(&ov->list);
	sfp_sim_overlay_free(ov);

	return 0;
}

static ssize_t apply_store(struct device *dev, struct device_attribute *attr,
			   const char *buf, size_t count)
{
	char *str __free(kfree) = kstrndup(buf, count, GFP_KERNEL);
	char *name;
	int ret;

	if (!str)
		return -ENOMEM;

	name = strim(str);
	if (!*name || strchr(name, '/'))
		return -EINVAL;

	guard(mutex)(&sfp_sim_overlay_lock);
	ret = sfp_sim_overlay_apply(dev, name);

	return ret ?: count;
}
static DEVICE_ATTR_WO(apply);

static ssize_t remove_store(struct device *dev, struct device_attribute *attr,
			    const char *buf, size_t count)
{
	char *str __free(kfree) = kstrndup(buf, count, GFP_KERNEL);
	struct sfp_sim_overlay *ov;
	int ret;

	if (!str)
		return -ENOMEM;

	guard(mutex)(&sfp_sim_overlay_lock);
	ov = sfp_sim_overlay_find(strim(str));
	if (!ov)
		return -ENOENT;

	ret = sfp_sim_overlay_remove(ov);

	return ret ?: count;
}
static DEVICE_ATTR_WO(remove);

static ssize_t applied_show(struct device *dev, struct device_attribute *attr,
			    char *buf)
{
	struct sfp_sim_overlay *ov;
	ssize_t len = 0;

	guard(mutex)(&sfp_sim_overlay_lock);
	list_for_each_entry(ov, &sfp_sim_overlays, list)
		len += sysfs_emit_at(buf, len, "%s\n", ov->name);

	return len;
}
static DEVICE_ATTR_RO(applied);

static struct attribute *sfp_sim_overlay_attrs[] = {
	&dev_attr_apply.attr,
	&dev_attr_remove.attr,
	&dev_attr_applied.attr,
	NULL
};
ATTRIBUTE_GROUPS(sfp_sim_overlay);

static int __init sfp_sim_overlay_init(void)
{
	int ret;

	ret = of_reconfig_notifier_register(&sfp_sim_overlay_nb);
	if (ret)
		return ret;

	sfp_sim_overlay_dev =
		faux_device_create_with_groups("sfp-sim-overlay", NULL, NULL,
					       sfp_sim_overlay_groups);
	if (!sfp_sim_overlay_dev) {
		of_reconfig_notifier_unregister(&sfp_sim_overlay_nb);
		return -ENODEV;
	}

	return 0;
}
module_init(sfp_sim_overlay_init);

static void __exit sfp_sim_overlay_exit(void)
{
	struct sfp_sim_overlay *ov, *tmp;

	faux_device_destroy(sfp_sim_overlay_dev);
	of_reconfig_notifier_unregister(&sfp_sim_overlay_nb);

	/* newest first, as overlays may depend on earlier ones */
	list_for_each_entry_safe_reverse(ov, tmp, &sfp_sim_overlays, list)
		sfp_sim_overlay_remove(ov);
}
module_exit(sfp_sim_overlay_exit);

MODULE_AUTHOR("Josua Mayer <josua@solid-run.com>");
MODULE_DESCRIPTION("SFP simulator overlay manager");
MODULE_LICENSE("GPL");
MODULE_SOFTDEP("pre: i2c-sim sfp-sim");
