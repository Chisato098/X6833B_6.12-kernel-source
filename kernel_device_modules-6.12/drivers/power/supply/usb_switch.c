// SPDX-License-Identifier: GPL-2.0-only
/* X6833B D+/D- mux, RFC detection/reset and exclusive connector ownership. */
#include <linux/capability.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/power_supply.h>
#include <linux/slab.h>
#include <linux/usb/role.h>
#include <linux/workqueue.h>
#include "charger_class.h"
#include "charger_transsion.h"
#include "tran_rfc_bus.h"
#include "tran_usb_owner.h"

struct tran_usb_switch {
	struct device *dev;
	struct charger_device *primary, *bridge;
	struct power_supply *charger, *psy;
	struct usb_role_switch *role;
	struct pinctrl *pins;
	struct pinctrl_state *low1, *low2, *high1, *high2, *sda, *scl;
	struct gpio_desc *reset;
	struct notifier_block psy_nb;
	struct delayed_work events;
	struct tran_rfc_bus_owner rfc_owner;
	struct tran_usb_lease rfc_lease;
	const struct tran_usb_guard *active_guard;
	struct device *client;
	enum tran_usb_path path;
	u64 generation;
	u32 target_uv, limit_ua, reset_ms;
	int error;
	bool ready, stopping, suspended, detected, revoked;
};

/* Lease tokens contain no devm pointer. Each operation revalidates the current
 * singleton/generation under this lock; stale consumers cannot access a rebound
 * mux. No owner callback or USB/RFC API may reenter while this lock is held.
 */
static DEFINE_MUTEX(usb_lock);
static struct tran_usb_switch *usb_switch;
static const struct tran_usb_guard *usb_guard;
static u64 usb_generation;
static int status(int ret) { return ret > 0 ? -EIO : ret; }
static void first_error(int *first, int ret) { if (!*first) *first = status(ret); }

static int normal_pins(struct tran_usb_switch *s)
{
	int ret = status(pinctrl_select_state(s->pins, s->low1));
	int second = status(pinctrl_select_state(s->pins, s->low2));
	return ret ?: second;
}
static int rfc_pins(struct tran_usb_switch *s)
{
	int ret = status(pinctrl_select_state(s->pins, s->high1));
	if (!ret) ret = status(pinctrl_select_state(s->pins, s->high2));
	if (!ret) ret = status(pinctrl_select_state(s->pins, s->sda));
	if (!ret) ret = status(pinctrl_select_state(s->pins, s->scl));
	return ret;
}
static int online(struct tran_usb_switch *s, bool dcp)
{
	union power_supply_propval v;
	int ret = status(power_supply_get_property(s->charger, POWER_SUPPLY_PROP_ONLINE, &v));
	if (ret) return ret;
	if (v.intval != 1) return v.intval == 0 ? -ENOTCONN : -ERANGE;
	if (!dcp) return 0;
	ret = status(power_supply_get_property(s->charger, POWER_SUPPLY_PROP_USB_TYPE, &v));
	return ret ?: (v.intval == POWER_SUPPLY_USB_TYPE_DCP ? 0 : -EPERM);
}
static void emergency_off(struct tran_usb_switch *s)
{
	int ret = status(charger_dev_enable(s->primary, false));
	int hzret = status(charger_dev_enable_hz(s->primary, true));
	if (ret || hzret) dev_err_ratelimited(s->dev, "mux emergency off failed: %d/%d\n", ret, hzret);
}

static int release_locked(struct tran_usb_switch *s)
{
	const struct tran_usb_guard *g = s->active_guard;
	u32 vbus = 0;
	int ret = 0;
	if (!s->client) return 0;
	if (g) first_error(&ret, g->end(g->data, s->client));
	/* Returning unknown/high VBUS to ordinary USB is not successful cleanup.
	 * Keep it isolated and latch a fault until an explicit safe reset/reprobe.
	 */
	first_error(&ret, charger_dev_get_vbus(s->primary, &vbus));
	if (!ret && vbus > 6000000) ret = -ERANGE;
	if (!ret) ret = normal_pins(s);
	if (ret) { s->error = ret; emergency_off(s); }
	if (g) module_put(g->owner);
	put_device(s->client);
	s->client = NULL; s->active_guard = NULL; s->path = 0;
	s->target_uv = s->limit_ua = 0;
	return ret;
}

int tran_usb_register_guard(const struct tran_usb_guard *guard)
{
	int ret = 0;
	if (!guard || !guard->dev || !guard->begin || !guard->check || !guard->end) return -EINVAL;
	mutex_lock(&usb_lock);
	if (usb_guard) ret = -EBUSY;
	else { get_device(guard->dev); usb_guard = guard; }
	mutex_unlock(&usb_lock); return ret;
}
EXPORT_SYMBOL_GPL(tran_usb_register_guard);
void tran_usb_unregister_guard(const struct tran_usb_guard *guard)
{
	if (!guard) return;
	mutex_lock(&usb_lock);
	if (usb_guard == guard) {
		if (usb_switch && usb_switch->active_guard == guard) {
			usb_switch->revoked = true;
			release_locked(usb_switch);
		}
		usb_guard = NULL; put_device(guard->dev);
	}
	mutex_unlock(&usb_lock);
}
EXPORT_SYMBOL_GPL(tran_usb_unregister_guard);

int tran_usb_claim(struct device *client, enum tran_usb_path path, u32 uv, u32 ua,
		   struct tran_usb_lease *lease)
{
	struct tran_usb_switch *s;
	const struct tran_usb_guard *g;
	enum usb_role role;
	int ret;
	if (!client || !lease || lease->generation || path < TRAN_USB_RFC || path > TRAN_USB_OTG ||
	    uv > INT_MAX || ua > INT_MAX) return -EINVAL;
	mutex_lock(&usb_lock);
	s = usb_switch; g = usb_guard;
	if (!s || !s->ready || s->stopping || s->suspended) { ret = -ENODEV; goto out; }
	if (s->client || s->error) { ret = s->error ?: -EBUSY; goto out; }
	if (usb_generation == U64_MAX) { ret = -EOVERFLOW; goto out; }
	if (!g || !try_module_get(g->owner)) { ret = -ENODEV; goto out; }
	role = usb_role_switch_get_role(s->role);
	ret = path == TRAN_USB_OTG ? (role == USB_ROLE_HOST ? 0 : -EBUSY) :
		(role == USB_ROLE_NONE ? online(s, true) : -EBUSY);
	if (!ret) ret = status(g->begin(g->data, client, path, uv, ua));
	if (ret) { module_put(g->owner); goto out; }
	s->client = get_device(client); s->active_guard = g;
	s->path = path; s->target_uv = uv; s->limit_ua = ua;
	s->generation = ++usb_generation; s->revoked = false;
	ret = path == TRAN_USB_RFC ? rfc_pins(s) : normal_pins(s);
	if (ret) { s->error = ret; release_locked(s); goto out; }
	*lease = (struct tran_usb_lease){ .generation = s->generation, .client = client };
out:
	mutex_unlock(&usb_lock); return ret;
}
EXPORT_SYMBOL_GPL(tran_usb_claim);
static bool matches(struct tran_usb_switch *s, const struct tran_usb_lease *lease)
{
	return s && lease && lease->generation && s->generation == lease->generation && s->client == lease->client;
}
int tran_usb_check(const struct tran_usb_lease *lease, u32 uv, u32 ua)
{
	struct tran_usb_switch *s;
	int ret;
	if (!lease || uv > INT_MAX || ua > INT_MAX) return -EINVAL;
	mutex_lock(&usb_lock); s = usb_switch;
	if (!matches(s, lease) || !s->ready || s->stopping || s->suspended) ret = -ENODEV;
	else if (s->revoked || s->error) ret = s->error ?: -ECANCELED;
	else if (uv > s->target_uv || ua > s->limit_ua) ret = -ERANGE;
	else if (s->path != TRAN_USB_OTG && (ret = online(s, true))) { }
	else if (usb_role_switch_get_role(s->role) != (s->path == TRAN_USB_OTG ? USB_ROLE_HOST : USB_ROLE_NONE)) ret = -EBUSY;
	else ret = status(s->active_guard->check(s->active_guard->data, s->client, s->path, uv, ua));
	mutex_unlock(&usb_lock); return ret;
}
EXPORT_SYMBOL_GPL(tran_usb_check);
int tran_usb_release(struct tran_usb_lease *lease)
{
	int ret;
	if (!lease) return -EINVAL;
	mutex_lock(&usb_lock);
	ret = matches(usb_switch, lease) ? release_locked(usb_switch) : -ENODEV;
	*lease = (struct tran_usb_lease){ };
	mutex_unlock(&usb_lock); return ret;
}
EXPORT_SYMBOL_GPL(tran_usb_release);

/* Called under RFC's bus_lock, never under usb_lock. The RFC core serializes
 * one complete packet transaction, including this owner's release callback.
 */
static int rfc_acquire(void *data, struct device *client, u32 mv, u32 ma)
{
	struct tran_usb_switch *s = data;
	if (mv > INT_MAX / 1000 || ma > INT_MAX / 1000) return -ERANGE;
	return tran_usb_claim(client, TRAN_USB_RFC, mv * 1000, ma * 1000, &s->rfc_lease);
}
static int rfc_release(void *data, struct device *client)
{
	struct tran_usb_switch *s = data;
	if (s->rfc_lease.client != client) return -EPERM;
	return tran_usb_release(&s->rfc_lease);
}

static void event_work(struct work_struct *work)
{
	struct tran_usb_switch *s = container_of(to_delayed_work(work), struct tran_usb_switch, events);
	struct tran_usb_lease lease = { };
	bool detected = false;
	int ret;
	mutex_lock(&usb_lock);
	if (!s->ready || s->stopping || s->suspended) { mutex_unlock(&usb_lock); return; }
	if (s->client) {
		if ((s->path != TRAN_USB_OTG && online(s, true)) ||
		    status(s->active_guard->check(s->active_guard->data, s->client, s->path, s->target_uv, s->limit_ua))) {
			s->revoked = true; emergency_off(s);
		}
		mutex_unlock(&usb_lock); return;
	}
	mutex_unlock(&usb_lock);
	ret = tran_usb_claim(s->dev, TRAN_USB_RFC, 0, 0, &lease);
	if (!ret) {
		ret = status(charger_dev_cp_rfc_detect(s->bridge, &detected));
		first_error(&ret, tran_usb_release(&lease));
	}
	mutex_lock(&usb_lock); s->detected = !ret && detected; mutex_unlock(&usb_lock);
	if (s->psy) power_supply_changed(s->psy);
}
static int psy_notify(struct notifier_block *nb, unsigned long event, void *data)
{
	struct tran_usb_switch *s = container_of(nb, struct tran_usb_switch, psy_nb);
	if (event == PSY_EVENT_PROP_CHANGED && data == s->charger)
		mod_delayed_work(system_wq, &s->events, 0);
	return NOTIFY_OK;
}

static ssize_t connector_state_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct tran_usb_switch *s = dev_get_drvdata(dev);
	ssize_t ret;
	mutex_lock(&usb_lock);
	ret = sysfs_emit(buf, "path=%u rfc_detected=%u revoked=%u error=%d\n", s->path, s->detected, s->revoked, s->error);
	mutex_unlock(&usb_lock); return ret;
}
static DEVICE_ATTR_RO(connector_state);
static ssize_t reset_rfc_store(struct device *dev, struct device_attribute *attr, const char *buf, size_t count)
{
	struct tran_usb_switch *s = dev_get_drvdata(dev);
	u32 vbus;
	int ret;
	if (!capable(CAP_SYS_ADMIN)) return -EPERM;
	if (!sysfs_streq(buf, "1")) return -EINVAL;
	mutex_lock(&usb_lock);
	if (!s->ready || s->stopping || s->suspended) { ret = -ESHUTDOWN; goto out; }
	if (s->client || usb_role_switch_get_role(s->role) != USB_ROLE_NONE) { ret = -EBUSY; goto out; }
	ret = status(charger_dev_get_vbus(s->primary, &vbus));
	if (ret || vbus > 6000000) { ret = ret ?: -ERANGE; goto out; }
	ret = gpiod_direction_output(s->reset, 1);
	if (!ret) { msleep(s->reset_ms); ret = gpiod_direction_output(s->reset, 0); }
	if (!ret) ret = normal_pins(s);
	if (!ret) { s->error = 0; s->detected = false; s->revoked = false; }
out:
	mutex_unlock(&usb_lock); return ret ?: count;
}
static DEVICE_ATTR_WO(reset_rfc);
static struct attribute *connector_attrs[] = { &dev_attr_connector_state.attr, &dev_attr_reset_rfc.attr, NULL };
ATTRIBUTE_GROUPS(connector);
static enum power_supply_property switch_properties[] = { POWER_SUPPLY_PROP_ONLINE, POWER_SUPPLY_PROP_USB_TYPE };
static int switch_get(struct power_supply *psy, enum power_supply_property prop, union power_supply_propval *v)
{
	struct tran_usb_switch *s = power_supply_get_drvdata(psy);
	return status(power_supply_get_property(s->charger, prop, v));
}
static const struct power_supply_desc switch_desc = { .name = "usb_switch", .type = POWER_SUPPLY_TYPE_USB,
	.properties = switch_properties, .num_properties = ARRAY_SIZE(switch_properties), .get_property = switch_get,
	.usb_types = BIT(POWER_SUPPLY_USB_TYPE_UNKNOWN) | BIT(POWER_SUPPLY_USB_TYPE_SDP) |
		BIT(POWER_SUPPLY_USB_TYPE_DCP) | BIT(POWER_SUPPLY_USB_TYPE_CDP) |
		BIT(POWER_SUPPLY_USB_TYPE_PD) | BIT(POWER_SUPPLY_USB_TYPE_PD_PPS) };

static void put_charger(void *data) { put_device(&((struct charger_device *)data)->dev); }
static void put_supply(void *data) { power_supply_put(data); }
static void put_role(void *data) { usb_role_switch_put(data); }
static void switch_stop(void *data)
{
	struct tran_usb_switch *s = data;
	mutex_lock(&usb_lock);
	s->stopping = true; s->ready = false; s->revoked = true;
	mutex_unlock(&usb_lock);
	/* bus_lock -> usb_lock is the RFC callback order; never reverse it. */
	tran_rfc_unregister_bus_owner(&s->rfc_owner);
	power_supply_unreg_notifier(&s->psy_nb);
	mutex_lock(&usb_lock);
	release_locked(s);
	if (usb_switch == s) usb_switch = NULL;
	mutex_unlock(&usb_lock);
	cancel_delayed_work_sync(&s->events);
}
static int switch_probe(struct platform_device *pdev)
{
	struct device_node *node = pdev->dev.of_node;
	struct power_supply_config config = { };
	struct tran_usb_switch *s;
	int ret;
	if (!of_property_read_bool(node, "transsion,experimental-port")) return -EPERM;
	s = devm_kzalloc(&pdev->dev, sizeof(*s), GFP_KERNEL); if (!s) return -ENOMEM;
	s->dev = &pdev->dev;
	ret = of_property_read_u32(node, "transsion,rfc-reset-ms", &s->reset_ms);
	if (ret || s->reset_ms < 5 || s->reset_ms > 1000) return ret ?: -ERANGE;
	s->primary = get_charger_by_name("primary_chg"); if (!s->primary) return -EPROBE_DEFER;
	ret = devm_add_action_or_reset(s->dev, put_charger, s->primary); if (ret) return ret;
	s->bridge = get_charger_by_name("primary_dvchg"); if (!s->bridge) return -EPROBE_DEFER;
	ret = devm_add_action_or_reset(s->dev, put_charger, s->bridge); if (ret) return ret;
	s->charger = power_supply_get_by_name("charger"); if (!s->charger) return -EPROBE_DEFER;
	ret = devm_add_action_or_reset(s->dev, put_supply, s->charger); if (ret) return ret;
	s->role = usb_role_switch_get(s->dev); if (IS_ERR(s->role)) return PTR_ERR(s->role);
	if (!s->role) return -ENODEV;
	ret = devm_add_action_or_reset(s->dev, put_role, s->role); if (ret) return ret;
	s->reset = devm_gpiod_get(s->dev, "rfc-reset", GPIOD_ASIS); if (IS_ERR(s->reset)) return PTR_ERR(s->reset);
	s->pins = devm_pinctrl_get(s->dev); if (IS_ERR(s->pins)) return PTR_ERR(s->pins);
#define PIN(field, name) do { s->field = pinctrl_lookup_state(s->pins, name); if (IS_ERR(s->field)) return PTR_ERR(s->field); } while (0)
	PIN(low1, "dv2_usb_switch_gpio_low1"); PIN(low2, "dv2_usb_switch_gpio_low2");
	PIN(high1, "dv2_usb_switch_gpio_high1"); PIN(high2, "dv2_usb_switch_gpio_high2");
	PIN(sda, "dv2_rfc_sda"); PIN(scl, "dv2_rfc_scl");
#undef PIN
	INIT_DELAYED_WORK(&s->events, event_work);
	s->psy_nb.notifier_call = psy_notify;
	s->rfc_owner = (struct tran_rfc_bus_owner){ .dev = s->dev, .owner = THIS_MODULE, .data = s, .acquire = rfc_acquire, .release = rfc_release };
	platform_set_drvdata(pdev, s);
	mutex_lock(&usb_lock);
	ret = usb_switch ? -EBUSY : 0; if (!ret) usb_switch = s;
	mutex_unlock(&usb_lock); if (ret) return ret;
	config.drv_data = s; config.of_node = node;
	s->psy = devm_power_supply_register(s->dev, &switch_desc, &config);
	if (IS_ERR(s->psy)) { ret = PTR_ERR(s->psy); s->psy = NULL; goto withdraw; }
	ret = power_supply_reg_notifier(&s->psy_nb); if (ret) goto withdraw;
	ret = tran_rfc_register_bus_owner(&s->rfc_owner); if (ret) goto notifier_unregister;
	ret = devm_add_action_or_reset(s->dev, switch_stop, s); if (ret) return ret;
	mutex_lock(&usb_lock); s->ready = true; mutex_unlock(&usb_lock);
	mod_delayed_work(system_wq, &s->events, 0);
	return 0;
notifier_unregister:
	power_supply_unreg_notifier(&s->psy_nb);
	cancel_delayed_work_sync(&s->events);
withdraw:
	mutex_lock(&usb_lock); if (usb_switch == s) usb_switch = NULL; mutex_unlock(&usb_lock);
	return ret;
}
static int switch_suspend(struct device *dev)
{
	struct tran_usb_switch *s = dev_get_drvdata(dev);
	int ret = 0;
	mutex_lock(&usb_lock);
	if (s->client) ret = -EBUSY; else s->suspended = true;
	mutex_unlock(&usb_lock); return ret;
}
static int switch_resume(struct device *dev)
{
	struct tran_usb_switch *s = dev_get_drvdata(dev);
	mutex_lock(&usb_lock); s->suspended = false; mutex_unlock(&usb_lock);
	mod_delayed_work(system_wq, &s->events, 0); return 0;
}
static DEFINE_SIMPLE_DEV_PM_OPS(switch_pm, switch_suspend, switch_resume);
static void switch_shutdown(struct platform_device *pdev)
{
	struct tran_usb_switch *s = platform_get_drvdata(pdev);
	int ret;
	mutex_lock(&usb_lock);
	s->stopping = true; s->ready = false; s->revoked = true;
	ret = release_locked(s);
	mutex_unlock(&usb_lock);
	cancel_delayed_work_sync(&s->events);
	if (ret) dev_err(s->dev, "USB ownership shutdown failed: %d\n", ret);
}
static const struct of_device_id switch_match[] = { { .compatible = "tran,usb_switch" }, { } };
MODULE_DEVICE_TABLE(of, switch_match);
static struct platform_driver switch_driver = {
	.probe = switch_probe, .shutdown = switch_shutdown,
	.driver = { .name = "tran_usb_switch", .of_match_table = switch_match, .dev_groups = connector_groups, .pm = pm_sleep_ptr(&switch_pm) },
};
module_platform_driver(switch_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Experimental X6833B exclusive USB/RFC mux with real policy-owner gate");
