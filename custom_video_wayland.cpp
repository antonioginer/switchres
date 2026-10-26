/**************************************************************

   custom_video_wayland.cpp - Linux Wayland video management layer

   ---------------------------------------------------------

   Switchres   Modeline generation engine for emulation

   License     GPL-2.0+
   Copyright   2010-2021 Chris Kennedy, Antonio Giner,
                         Alexandre Wodarczyk, Gil Delescluse

 **************************************************************/

// Wayland compositors own the display: modes are set by asking the
// compositor, through wlr-output-management (wlroots compositors) or
// kde-output-management (KWin). Version 5 of wlr-output-management and
// version 22 of kde-output-management carry full timings (modelines). Older
// versions only allow width x height @ refresh, leaving the timings to the
// compositor, so only advertised modes are used then.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <wayland-client.h>
#include "wlr-output-management-unstable-v1-client-protocol.h"
#include "kde-output-device-v2-client-protocol.h"
#include "kde-output-management-v2-client-protocol.h"

#include "custom_video_wayland.h"
#include "log.h"

#define WAYLAND_TIMINGS_VERSION 5
#define WAYLAND_MAX_VERSION 5

// kde-output-management: add_cvt, and the cvt event on modes
#define KDE_TIMINGS_VERSION 22
#define KDE_DEVICE_TIMINGS_VERSION 24
#define KDE_DEVICE_MAX_VERSION 24

// DRM_MODE_FLAG_* values, mirrored by zwlr_output_mode_v1.timing_flags
#define WL_FLAG_PHSYNC    0x01
#define WL_FLAG_NHSYNC    0x02
#define WL_FLAG_PVSYNC    0x04
#define WL_FLAG_NVSYNC    0x08
#define WL_FLAG_INTERLACE 0x10
#define WL_FLAG_DBLSCAN   0x20

enum
{
	CONFIG_PENDING = 0,
	CONFIG_SUCCEEDED,
	CONFIG_FAILED,
	CONFIG_CANCELLED
};

static wayland_timing *self(void *data) { return (wayland_timing *)data; }

//============================================================
//  Protocol listeners
//============================================================

// zwlr_output_mode_v1

static void mode_size(void *data, zwlr_output_mode_v1 *, int32_t width, int32_t height)
{
	wayland_mode *m = (wayland_mode *)data;
	m->width = width;
	m->height = height;
}

static void mode_refresh(void *data, zwlr_output_mode_v1 *, int32_t refresh)
{
	((wayland_mode *)data)->refresh = refresh;
}

static void mode_preferred(void *data, zwlr_output_mode_v1 *)
{
	((wayland_mode *)data)->preferred = true;
}

static void mode_finished(void *data, zwlr_output_mode_v1 *);

static void mode_name(void *data, zwlr_output_mode_v1 *, const char *name)
{
	((wayland_mode *)data)->name = name;
}

static void mode_timings(void *data, zwlr_output_mode_v1 *, uint32_t clock,
	uint32_t hdisplay, uint32_t hsync_start, uint32_t hsync_end, uint32_t htotal,
	uint32_t vdisplay, uint32_t vsync_start, uint32_t vsync_end, uint32_t vtotal, uint32_t flags)
{
	wayland_mode *m = (wayland_mode *)data;
	m->has_timings = true;
	m->timings = { clock, hdisplay, hsync_start, hsync_end, htotal, vdisplay, vsync_start, vsync_end, vtotal, flags };
}

static const zwlr_output_mode_v1_listener mode_listener =
{
	mode_size,
	mode_refresh,
	mode_preferred,
	mode_finished,
	mode_name,
	mode_timings,
};

// zwlr_output_head_v1, user data is the wayland_head, the backend is reached through the manager

static wayland_timing *s_instance = nullptr;

static void head_name(void *data, zwlr_output_head_v1 *, const char *name)
{
	((wayland_head *)data)->name = name;
}

static void head_description(void *, zwlr_output_head_v1 *, const char *) {}
static void head_physical_size(void *, zwlr_output_head_v1 *, int32_t, int32_t) {}

static void head_mode(void *data, zwlr_output_head_v1 *, zwlr_output_mode_v1 *mode)
{
	s_instance->on_mode((wayland_head *)data, mode);
}

static void head_enabled(void *data, zwlr_output_head_v1 *, int32_t enabled)
{
	wayland_head *h = (wayland_head *)data;
	h->enabled = enabled;
	if (!enabled)
		h->current_mode = nullptr;
}

static void head_current_mode(void *data, zwlr_output_head_v1 *, zwlr_output_mode_v1 *mode)
{
	wayland_head *h = (wayland_head *)data;
	h->current_mode = (wayland_mode *)zwlr_output_mode_v1_get_user_data(mode);
}

static void head_position(void *data, zwlr_output_head_v1 *, int32_t x, int32_t y)
{
	wayland_head *h = (wayland_head *)data;
	h->x = x;
	h->y = y;
}

static void head_transform(void *data, zwlr_output_head_v1 *, int32_t transform)
{
	((wayland_head *)data)->transform = transform;
}

static void head_scale(void *data, zwlr_output_head_v1 *, wl_fixed_t scale)
{
	((wayland_head *)data)->scale = wl_fixed_to_double(scale);
}

static void head_finished(void *data, zwlr_output_head_v1 *)
{
	s_instance->on_head_finished((wayland_head *)data);
}

static void head_make(void *, zwlr_output_head_v1 *, const char *) {}
static void head_model(void *, zwlr_output_head_v1 *, const char *) {}
static void head_serial_number(void *, zwlr_output_head_v1 *, const char *) {}
static void head_adaptive_sync(void *, zwlr_output_head_v1 *, uint32_t) {}

static const zwlr_output_head_v1_listener head_listener =
{
	head_name,
	head_description,
	head_physical_size,
	head_mode,
	head_enabled,
	head_current_mode,
	head_position,
	head_transform,
	head_scale,
	head_finished,
	head_make,
	head_model,
	head_serial_number,
	head_adaptive_sync,
};

static void mode_finished(void *data, zwlr_output_mode_v1 *)
{
	s_instance->on_mode_finished((wayland_mode *)data);
}

// zwlr_output_manager_v1

static void manager_head(void *data, zwlr_output_manager_v1 *, zwlr_output_head_v1 *head)
{
	self(data)->on_head(head);
}

static void manager_done(void *data, zwlr_output_manager_v1 *, uint32_t serial)
{
	self(data)->on_done(serial);
}

static void manager_finished(void *, zwlr_output_manager_v1 *) {}

static const zwlr_output_manager_v1_listener manager_listener =
{
	manager_head,
	manager_done,
	manager_finished,
};

// zwlr_output_configuration_v1

static void config_succeeded(void *data, zwlr_output_configuration_v1 *)
{
	self(data)->on_config_result(CONFIG_SUCCEEDED);
}

static void config_failed(void *data, zwlr_output_configuration_v1 *)
{
	self(data)->on_config_result(CONFIG_FAILED);
}

static void config_cancelled(void *data, zwlr_output_configuration_v1 *)
{
	self(data)->on_config_result(CONFIG_CANCELLED);
}

static const zwlr_output_configuration_v1_listener config_listener =
{
	config_succeeded,
	config_failed,
	config_cancelled,
};

// wl_registry

static void registry_global(void *data, wl_registry *registry, uint32_t name, const char *interface, uint32_t version)
{
	self(data)->on_global(registry, name, interface, version);
}

static void registry_global_remove(void *, wl_registry *, uint32_t) {}

static const wl_registry_listener registry_listener =
{
	registry_global,
	registry_global_remove,
};

// kde-output-management: generic dispatchers, by event name, so that new
// protocol versions don't need new listeners

static int kde_registry_dispatch(const void *, void *, uint32_t, const wl_message *msg, wl_argument *args)
{
	if (strcmp(msg->name, "output") == 0)
		s_instance->kde_on_device((kde_output_device_v2 *)args[0].o);
	return 0;
}

static int kde_device_dispatch(const void *, void *target, uint32_t, const wl_message *msg, wl_argument *args)
{
	s_instance->kde_device_event((wayland_head *)wl_proxy_get_user_data((wl_proxy *)target), msg->name, args);
	return 0;
}

static int kde_mode_dispatch(const void *, void *target, uint32_t, const wl_message *msg, wl_argument *args)
{
	s_instance->kde_mode_event((wayland_mode *)wl_proxy_get_user_data((wl_proxy *)target), msg->name, args);
	return 0;
}

static int kde_config_dispatch(const void *, void *, uint32_t, const wl_message *msg, wl_argument *args)
{
	if (strcmp(msg->name, "applied") == 0)
		s_instance->on_config_result(CONFIG_SUCCEEDED);
	else if (strcmp(msg->name, "failed") == 0)
		s_instance->on_config_result(CONFIG_FAILED);
	else if (strcmp(msg->name, "failure_reason") == 0)
		log_error("Wayland: (kde) compositor failure reason: %s\n", args[0].s);
	return 0;
}

//============================================================
//  Helpers
//============================================================

static void modeline_to_timings(modeline *mode, wl_timings *t)
{
	t->clock       = mode->pclock / 1000;
	t->hdisplay    = mode->hactive;
	t->hsync_start = mode->hbegin;
	t->hsync_end   = mode->hend;
	t->htotal      = mode->htotal;
	t->vdisplay    = mode->vactive;
	t->vsync_start = mode->vbegin;
	t->vsync_end   = mode->vend;
	t->vtotal      = mode->vtotal;
	t->flags       = (mode->interlace ? WL_FLAG_INTERLACE : 0) | (mode->doublescan ? WL_FLAG_DBLSCAN : 0) |
	                 (mode->hsync ? WL_FLAG_PHSYNC : WL_FLAG_NHSYNC) | (mode->vsync ? WL_FLAG_PVSYNC : WL_FLAG_NVSYNC);
}

static bool same_timings(const wl_timings *a, const wl_timings *b)
{
	return a->clock == b->clock &&
		a->hdisplay == b->hdisplay && a->hsync_start == b->hsync_start && a->hsync_end == b->hsync_end && a->htotal == b->htotal &&
		a->vdisplay == b->vdisplay && a->vsync_start == b->vsync_start && a->vsync_end == b->vsync_end && a->vtotal == b->vtotal &&
		(a->flags & (WL_FLAG_INTERLACE | WL_FLAG_DBLSCAN)) == (b->flags & (WL_FLAG_INTERLACE | WL_FLAG_DBLSCAN)) &&
		((a->flags & WL_FLAG_PHSYNC) != 0) == ((b->flags & WL_FLAG_PHSYNC) != 0) &&
		((a->flags & WL_FLAG_PVSYNC) != 0) == ((b->flags & WL_FLAG_PVSYNC) != 0);
}

static bool is_sr_mode(const wayland_mode *m)
{
	return m->name.compare(0, 3, "SR-") == 0;
}

// Our own modes: named SR- (wlr), or custom modes we created (KDE has no names)
bool wayland_timing::owned(const wayland_mode *m)
{
	if (m_proto == PROTO_WLR)
		return is_sr_mode(m);

	if (!m->custom || !m->has_timings)
		return false;
	for (auto &c : m_created)
		if (same_timings(&c, &m->timings))
			return true;
	return false;
}

void wayland_timing::destroy_mode(wayland_mode *mode)
{
	if (mode->obj)
		zwlr_output_mode_v1_destroy(mode->obj);
	if (mode->kobj)
		wl_proxy_destroy((wl_proxy *)mode->kobj);
	delete mode;
}

//============================================================
//  wayland_timing::wayland_timing
//============================================================

wayland_timing::wayland_timing(char *device_name, custom_video_settings *vs)
{
	m_vs = *vs;
	strncpy(m_device_name, device_name, sizeof(m_device_name) - 1);
	m_device_name[sizeof(m_device_name) - 1] = 0;
}

//============================================================
//  wayland_timing::~wayland_timing
//============================================================

wayland_timing::~wayland_timing()
{
	for (auto head : m_heads)
	{
		for (auto mode : head->modes)
			destroy_mode(mode);
		if (head->obj)
			zwlr_output_head_v1_destroy(head->obj);
		if (head->kobj)
			wl_proxy_destroy((wl_proxy *)head->kobj);
		delete head;
	}
	m_heads.clear();

	if (m_manager)
		zwlr_output_manager_v1_destroy(m_manager);
	if (m_kde_manager)
		kde_output_management_v2_destroy(m_kde_manager);
	if (m_registry)
		wl_registry_destroy(m_registry);
	if (m_display)
		wl_display_disconnect(m_display);

	if (s_instance == this)
		s_instance = nullptr;
}

//============================================================
//  wayland_timing::init
//============================================================

bool wayland_timing::init()
{
	log_verbose("Wayland: <%d> (init) loading Wayland support\n", m_id);

	if (s_instance != nullptr)
	{
		log_error("Wayland: <%d> (init) [ERROR] only one Wayland backend instance is supported\n", m_id);
		return false;
	}

	m_display = wl_display_connect(nullptr);
	if (m_display == nullptr)
	{
		log_verbose("Wayland: <%d> (init) no Wayland compositor found\n", m_id);
		return false;
	}

	s_instance = this;
	m_registry = wl_display_get_registry(m_display);
	wl_registry_add_listener(m_registry, &registry_listener, this);
	wl_display_roundtrip(m_display);

	// Prefer the protocol which carries timings
	if (m_manager != nullptr && m_manager_version >= WAYLAND_TIMINGS_VERSION)
		m_proto = PROTO_WLR;
	else if (m_kde_manager != nullptr && m_kde_version >= KDE_TIMINGS_VERSION && m_kde_device_version >= KDE_DEVICE_TIMINGS_VERSION)
		m_proto = PROTO_KDE;
	else if (m_manager != nullptr)
		m_proto = PROTO_WLR;
	else if (m_kde_manager != nullptr)
		m_proto = PROTO_KDE;
	else
	{
		log_error("Wayland: <%d> (init) [ERROR] compositor supports neither wlr-output-management nor kde-output-management\n", m_id);
		return false;
	}
	m_custom_timings = (m_proto == PROTO_WLR && m_manager_version >= WAYLAND_TIMINGS_VERSION) ||
		(m_proto == PROTO_KDE && m_kde_version >= KDE_TIMINGS_VERSION && m_kde_device_version >= KDE_DEVICE_TIMINGS_VERSION);

	// Wait for the initial head and mode description
	if (m_proto == PROTO_WLR)
	{
		while (!m_done)
			if (wl_display_dispatch(m_display) < 0)
				return false;
	}
	else
	{
		// Devices, then their modes, then the modes' properties
		for (int i = 0; i < 3; i++)
			if (wl_display_roundtrip(m_display) < 0)
				return false;
	}

	if (strcmp(m_device_name, "auto") && strcmp(m_device_name, ""))
		m_head_name = m_device_name;

	m_head = find_head();
	if (m_head == nullptr)
	{
		log_error("Wayland: <%d> (init) [ERROR] no output matching '%s'\n", m_id, m_device_name);
		return false;
	}

	log_info("Wayland: <%d> (init) output %s, %s version %d, %s\n", m_id, m_head->name.c_str(),
		m_proto == PROTO_WLR ? "wlr-output-management" : "kde-output-management",
		m_proto == PROTO_WLR ? m_manager_version : m_kde_version,
		m_custom_timings ? "custom timings supported" : "custom timings not supported, only advertised modes can be used");

	// SR- modes left behind by an instance which didn't exit cleanly. KDE modes
	// have no names, ours can't be told apart there.
	if (m_proto == PROTO_WLR && m_custom_timings)
	{
		std::vector<wayland_mode *> stale;
		for (auto m : m_head->modes)
			if (is_sr_mode(m) && m != m_head->current_mode)
				stale.push_back(m);
		for (auto m : stale)
			remove_mode(m);
	}

	return true;
}

//============================================================
//  Event sinks
//============================================================

void wayland_timing::on_global(wl_registry *registry, uint32_t name, const char *interface, uint32_t version)
{
	if (strcmp(interface, zwlr_output_manager_v1_interface.name) == 0)
	{
		m_manager_version = version < WAYLAND_MAX_VERSION ? version : WAYLAND_MAX_VERSION;
		m_manager = (zwlr_output_manager_v1 *)wl_registry_bind(registry, name, &zwlr_output_manager_v1_interface, m_manager_version);
		zwlr_output_manager_v1_add_listener(m_manager, &manager_listener, this);
	}
	else if (strcmp(interface, kde_output_management_v2_interface.name) == 0)
	{
		m_kde_version = version < KDE_TIMINGS_VERSION ? version : KDE_TIMINGS_VERSION;
		m_kde_manager = (kde_output_management_v2 *)wl_registry_bind(registry, name, &kde_output_management_v2_interface, m_kde_version);
	}
	// KWin 6 announces outputs through a registry, older versions as globals
	else if (strcmp(interface, kde_output_device_registry_v2_interface.name) == 0)
	{
		m_kde_device_version = version < KDE_DEVICE_MAX_VERSION ? version : KDE_DEVICE_MAX_VERSION;
		wl_proxy *r = (wl_proxy *)wl_registry_bind(registry, name, &kde_output_device_registry_v2_interface, m_kde_device_version);
		wl_proxy_add_dispatcher(r, kde_registry_dispatch, nullptr, this);
	}
	else if (strcmp(interface, kde_output_device_v2_interface.name) == 0)
	{
		uint32_t v = version < KDE_DEVICE_MAX_VERSION ? version : KDE_DEVICE_MAX_VERSION;
		if (m_kde_device_version == 0 || v < m_kde_device_version)
			m_kde_device_version = v;
		kde_on_device((kde_output_device_v2 *)wl_registry_bind(registry, name, &kde_output_device_v2_interface, v));
	}
}

void wayland_timing::kde_on_device(kde_output_device_v2 *obj)
{
	wayland_head *head = new wayland_head();
	head->kobj = obj;
	head->scale = 1.0;
	m_heads.push_back(head);
	wl_proxy_add_dispatcher((wl_proxy *)obj, kde_device_dispatch, nullptr, head);
}

void wayland_timing::kde_device_event(wayland_head *head, const char *event, wl_argument *args)
{
	if (strcmp(event, "name") == 0)
		head->name = args[0].s;
	else if (strcmp(event, "enabled") == 0)
		head->enabled = args[0].i;
	else if (strcmp(event, "mode") == 0)
	{
		wayland_mode *mode = new wayland_mode();
		mode->kobj = (kde_output_device_mode_v2 *)args[0].o;
		mode->head = head;
		head->modes.push_back(mode);
		wl_proxy_add_dispatcher((wl_proxy *)mode->kobj, kde_mode_dispatch, nullptr, mode);
	}
	else if (strcmp(event, "current_mode") == 0 && args[0].o != nullptr)
		head->current_mode = (wayland_mode *)wl_proxy_get_user_data((wl_proxy *)args[0].o);
	else if (strcmp(event, "removed") == 0)
		on_head_finished(head);
}

void wayland_timing::kde_mode_event(wayland_mode *mode, const char *event, wl_argument *args)
{
	if (strcmp(event, "size") == 0)
	{
		mode->width = args[0].i;
		mode->height = args[1].i;
	}
	else if (strcmp(event, "refresh") == 0)
		mode->refresh = args[0].i;
	else if (strcmp(event, "preferred") == 0)
		mode->preferred = true;
	else if (strcmp(event, "flags") == 0)
		mode->custom = args[0].u & KDE_OUTPUT_DEVICE_MODE_V2_FLAGS_CUSTOM;
	else if (strcmp(event, "cvt") == 0)
	{
		// dot_clock, h display/sync start/sync end/total/skew, v display/sync start/sync end/total/scan, flags
		mode->has_timings = true;
		mode->timings = { args[0].u, args[1].u, args[2].u, args[3].u, args[4].u,
			args[6].u, args[7].u, args[8].u, args[9].u, args[11].u };
	}
	else if (strcmp(event, "removed") == 0)
		on_mode_finished(mode);
}

void wayland_timing::on_head(zwlr_output_head_v1 *obj)
{
	wayland_head *head = new wayland_head();
	head->obj = obj;
	head->scale = 1.0;
	m_heads.push_back(head);
	zwlr_output_head_v1_add_listener(obj, &head_listener, head);
}

void wayland_timing::on_head_finished(wayland_head *head)
{
	for (auto mode : head->modes)
		destroy_mode(mode);
	if (head->obj)
		zwlr_output_head_v1_destroy(head->obj);
	if (head->kobj)
		wl_proxy_destroy((wl_proxy *)head->kobj);

	for (auto it = m_heads.begin(); it != m_heads.end(); ++it)
		if (*it == head)
		{
			m_heads.erase(it);
			break;
		}

	if (m_head == head)
	{
		log_error("Wayland: <%d> output %s disappeared\n", m_id, head->name.c_str());
		m_head = nullptr;
	}
	delete head;
}

void wayland_timing::on_mode(wayland_head *head, zwlr_output_mode_v1 *obj)
{
	wayland_mode *mode = new wayland_mode();
	mode->obj = obj;
	mode->head = head;
	head->modes.push_back(mode);
	zwlr_output_mode_v1_add_listener(obj, &mode_listener, mode);
}

void wayland_timing::on_mode_finished(wayland_mode *mode)
{
	wayland_head *head = mode->head;
	for (auto it = head->modes.begin(); it != head->modes.end(); ++it)
		if (*it == mode)
		{
			head->modes.erase(it);
			break;
		}
	if (head->current_mode == mode)
		head->current_mode = nullptr;
	destroy_mode(mode);
}

void wayland_timing::on_done(uint32_t serial)
{
	m_serial = serial;
	m_done = true;
}

void wayland_timing::on_config_result(int result)
{
	m_config_result = result;
}

//============================================================
//  wayland_timing::sync
//============================================================

bool wayland_timing::sync()
{
	if (m_display == nullptr)
		return false;

	// Process any pending changes from the compositor
	if (wl_display_roundtrip(m_display) < 0)
	{
		log_error("Wayland: <%d> [ERROR] lost connection to the compositor\n", m_id);
		return false;
	}

	if (m_head == nullptr)
		m_head = find_head();

	return m_head != nullptr;
}

//============================================================
//  wayland_timing::find_head
//============================================================

wayland_head *wayland_timing::find_head()
{
	// Explicit output: connector name, or position among the enabled outputs
	// ("screen[0-9]" or a number, as with the other backends)
	if (!m_head_name.empty())
	{
		const char *pos = m_head_name.c_str();
		if (!strncmp(pos, "screen", 6) && pos[6] != 0)
			pos += 6;

		char *end;
		long index = strtol(pos, &end, 10);
		if (*end == 0)
		{
			for (auto head : m_heads)
				if (head->enabled && index-- == 0)
					return head;
			return nullptr;
		}

		for (auto head : m_heads)
			if (head->name == m_head_name)
				return head;

		return nullptr;
	}

	// Auto: first enabled output
	for (auto head : m_heads)
		if (head->enabled)
			return head;

	return nullptr;
}

//============================================================
//  wayland_timing::find_mode
//============================================================

wayland_mode *wayland_timing::find_mode(modeline *mode)
{
	if (m_head == nullptr)
		return nullptr;

	if (m_custom_timings)
	{
		wl_timings t;
		modeline_to_timings(mode, &t);
		wayland_mode *m = find_mode(&t, false);
		if (m != nullptr || mode->pclock != 0)
			return m;
		// System mode reported without timings (KDE native modes may have none)
	}

	// No timings: only modes reported by get_timing can be matched, a
	// calculated modeline (with a pixel clock) could otherwise match an
	// advertised mode of the same size and refresh but different timings
	if (mode->pclock != 0)
		return nullptr;

	for (auto m : m_head->modes)
		if (!m->has_timings && m->width == mode->width && m->height == mode->height && (m->refresh + 500) / 1000 == mode->refresh)
			return m;

	return nullptr;
}

wayland_mode *wayland_timing::find_mode(const wl_timings *t, bool sr_only)
{
	if (m_head == nullptr)
		return nullptr;

	// Prefer our own modes when several share the same timings
	wayland_mode *found = nullptr;
	for (auto m : m_head->modes)
		if (m->has_timings && same_timings(&m->timings, t) && (!sr_only || owned(m)))
		{
			if (owned(m))
				return m;
			if (found == nullptr)
				found = m;
		}

	return found;
}

//============================================================
//  wayland_timing::remove_mode
//============================================================

bool wayland_timing::remove_mode(wayland_mode *mode)
{
	if (mode == m_head->current_mode)
	{
		log_verbose("Wayland: <%d> (remove_mode) %s is in use, kept\n", m_id, mode->name.c_str());
		return false;
	}

	char label[64];
	snprintf(label, sizeof(label), "%s %dx%d@%.3f", mode->name.c_str(), mode->width, mode->height, mode->refresh / 1000.0);
	std::string name = label;
	log_verbose("Wayland: <%d> (remove_mode) removing %s\n", m_id, name.c_str());

	if (m_proto == PROTO_WLR)
	{
		zwlr_output_head_v1_remove_custom_mode(m_head->obj, mode->obj);

		// The mode object is finished by the compositor on success
		if (wl_display_roundtrip(m_display) < 0)
			return false;
	}
	else if (!kde_set_custom_modes(nullptr, mode))
		return false;

	for (auto m : m_head->modes)
		if (m == mode)
		{
			log_error("Wayland: <%d> (remove_mode) [ERROR] the compositor kept %s\n", m_id, name.c_str());
			return false;
		}

	return true;
}

//============================================================
//  wayland_timing::collect_created
//============================================================

void wayland_timing::collect_created()
{
	// Remove the SR- modes created earlier which are no longer in use
	for (auto it = m_created.begin(); it != m_created.end(); )
	{
		wayland_mode *m = find_mode(&*it, true);
		if (m == nullptr)
			it = m_created.erase(it);
		else if (m != m_head->current_mode && remove_mode(m))
			it = m_created.erase(it);
		else
			++it;
	}
}

//============================================================
//  wayland_timing::apply
//============================================================

bool wayland_timing::apply(modeline *mode, wayland_mode *existing)
{
	return m_proto == PROTO_KDE ? apply_kde(mode, existing) : apply_wlr(mode, existing);
}

//============================================================
//  wayland_timing::kde_commit
//============================================================

bool wayland_timing::kde_commit(kde_output_configuration_v2 *config)
{
	wl_proxy_add_dispatcher((wl_proxy *)config, kde_config_dispatch, nullptr, this);
	m_config_result = CONFIG_PENDING;
	kde_output_configuration_v2_apply(config);

	while (m_config_result == CONFIG_PENDING)
		if (wl_display_dispatch(m_display) < 0)
			break;

	kde_output_configuration_v2_destroy(config);

	// Pick up the new modes and current mode
	return wl_display_roundtrip(m_display) >= 0 && m_config_result == CONFIG_SUCCEEDED;
}

//============================================================
//  wayland_timing::kde_set_custom_modes
//============================================================

bool wayland_timing::kde_set_custom_modes(const wl_timings *add, wayland_mode *exclude)
{
	// The list replaces all custom modes of the output: keep the user's ones.
	// When adding a mode, our own unused modes are dropped at the same time:
	// KWin regenerates all modes on each list, which must not happen right
	// after a mode switch, as it may cancel the switch
	kde_mode_list_v2 *list = kde_output_management_v2_create_mode_list(m_kde_manager);
	for (auto m : m_head->modes)
	{
		if (!m->custom || m == exclude)
			continue;
		if (add != nullptr && owned(m) && m != m_head->current_mode)
			continue;
		if (!m->has_timings)
		{
			log_error("Wayland: <%d> (kde) [ERROR] custom mode %dx%d has no timings, can't keep it\n", m_id, m->width, m->height);
			kde_mode_list_v2_destroy(list);
			return false;
		}
		const wl_timings *t = &m->timings;
		kde_mode_list_v2_add_cvt(list, t->clock, t->hdisplay, t->hsync_start, t->hsync_end, t->htotal, 0,
			t->vdisplay, t->vsync_start, t->vsync_end, t->vtotal, 0, t->flags);
	}
	if (add != nullptr)
		kde_mode_list_v2_add_cvt(list, add->clock, add->hdisplay, add->hsync_start, add->hsync_end, add->htotal, 0,
			add->vdisplay, add->vsync_start, add->vsync_end, add->vtotal, 0, add->flags);

	kde_output_configuration_v2 *config = kde_output_management_v2_create_configuration(m_kde_manager);
	kde_output_configuration_v2_set_custom_modes(config, m_head->kobj, list);
	bool ok = kde_commit(config);
	kde_mode_list_v2_destroy(list);
	return ok;
}

//============================================================
//  wayland_timing::apply_kde
//============================================================

bool wayland_timing::apply_kde(modeline *mode, wayland_mode *existing)
{
	if (existing == nullptr)
	{
		wl_timings t;
		modeline_to_timings(mode, &t);
		if (!kde_set_custom_modes(&t, nullptr))
			return false;

		existing = find_mode(&t, false);
		if (existing == nullptr)
		{
			log_error("Wayland: <%d> (kde) [ERROR] the compositor didn't add the mode\n", m_id);
			return false;
		}
	}

	kde_output_configuration_v2 *config = kde_output_management_v2_create_configuration(m_kde_manager);
	kde_output_configuration_v2_mode(config, m_head->kobj, existing->kobj);
	return kde_commit(config);
}

//============================================================
//  wayland_timing::apply_wlr
//============================================================

bool wayland_timing::apply_wlr(modeline *mode, wayland_mode *existing)
{
	for (int attempt = 0; attempt < 3; attempt++)
	{
		zwlr_output_configuration_v1 *config = zwlr_output_manager_v1_create_configuration(m_manager, m_serial);
		zwlr_output_configuration_v1_add_listener(config, &config_listener, this);

		// Every head must be part of the configuration, untouched ones keep their state
		for (auto head : m_heads)
		{
			if (head != m_head && !head->enabled)
			{
				zwlr_output_configuration_v1_disable_head(config, head->obj);
				continue;
			}

			zwlr_output_configuration_head_v1 *config_head = zwlr_output_configuration_v1_enable_head(config, head->obj);
			if (head != m_head)
				continue;

			if (existing != nullptr)
				zwlr_output_configuration_head_v1_set_mode(config_head, existing->obj);
			else
			{
				wl_timings t;
				modeline_to_timings(mode, &t);
				char name[32];
				snprintf(name, sizeof(name), "SR-%d_%dx%d@%.02f%s", m_id, mode->hactive, mode->vactive, mode->vfreq, mode->interlace ? "i" : "");
				zwlr_output_configuration_head_v1_set_custom_timings(config_head, t.clock,
					t.hdisplay, t.hsync_start, t.hsync_end, t.htotal,
					t.vdisplay, t.vsync_start, t.vsync_end, t.vtotal, t.flags, name);
			}
		}

		m_config_result = CONFIG_PENDING;
		zwlr_output_configuration_v1_apply(config);

		while (m_config_result == CONFIG_PENDING)
			if (wl_display_dispatch(m_display) < 0)
			{
				zwlr_output_configuration_v1_destroy(config);
				return false;
			}

		zwlr_output_configuration_v1_destroy(config);

		if (m_config_result == CONFIG_SUCCEEDED)
		{
			// The new state, if any, is sent along with the result: a roundtrip
			// is enough to get the new mode and current mode
			return wl_display_roundtrip(m_display) >= 0;
		}

		if (m_config_result == CONFIG_FAILED)
			return false;

		// Cancelled: the output configuration changed meanwhile, retry with the new serial
		log_verbose("Wayland: <%d> (apply) configuration cancelled, retrying\n", m_id);
		wl_display_roundtrip(m_display);
	}

	return false;
}

//============================================================
//  wayland_timing::add_mode
//============================================================

bool wayland_timing::add_mode(modeline *mode)
{
	// Modes are registered by the compositor when they're applied
	return mode != nullptr;
}

//============================================================
//  wayland_timing::delete_mode
//============================================================

bool wayland_timing::delete_mode(modeline *mode)
{
	if (mode == nullptr)
		return false;

	if (!m_custom_timings || !sync())
		return true;

	wl_timings t;
	modeline_to_timings(mode, &t);

	// Only our own modes can be removed, others are left alone
	wayland_mode *m = find_mode(&t, true);
	bool removed = (m == nullptr) || remove_mode(m);

	for (auto it = m_created.begin(); it != m_created.end(); ++it)
		if (same_timings(&*it, &t))
		{
			if (removed)
				m_created.erase(it);
			break;
		}

	return removed;
}

//============================================================
//  wayland_timing::update_mode
//============================================================

bool wayland_timing::update_mode(modeline *mode)
{
	// New timings make a new mode on the next set_timing, the previous one is
	// collected once no longer in use
	return mode != nullptr;
}

//============================================================
//  wayland_timing::process_modelist
//============================================================

bool wayland_timing::process_modelist(std::vector<modeline *> modelist)
{
	bool error = false;

	for (auto &mode : modelist)
	{
		bool result = true;

		if (mode->type & MODE_DELETE)
			result = delete_mode(mode);
		else if (mode->type & MODE_ADD)
			result = add_mode(mode);
		else if (mode->type & MODE_UPDATE)
			result = update_mode(mode);

		if (result)
			mode->type &= ~MODE_ERROR;
		else
		{
			mode->type |= MODE_ERROR;
			error = true;
		}
	}

	return !error;
}

//============================================================
//  wayland_timing::set_timing
//============================================================

bool wayland_timing::set_timing(modeline *mode)
{
	if (mode == nullptr || mode->hactive == 0 || mode->vactive == 0)
		return false;

	if (!sync())
		return false;

	mode->type |= CUSTOM_VIDEO_TIMING_WAYLAND;

	// Reuse an existing mode object if the compositor already knows these timings
	wayland_mode *existing = find_mode(mode);

	if (existing != nullptr && existing == m_head->current_mode)
	{
		log_verbose("Wayland: <%d> (set_timing) mode already active\n", m_id);
		return true;
	}

	// Without timings, the compositor would pick its own timings for the size
	// and refresh, possibly out of range for the monitor: only advertised modes
	// are safe
	if (existing == nullptr && !m_custom_timings)
	{
		log_error("Wayland: <%d> (set_timing) [ERROR] the compositor doesn't support custom timings, can't set %dx%d%s %.3fHz\n",
			m_id, mode->hactive, mode->vactive, mode->interlace ? "i" : "", mode->vfreq);
		return false;
	}

	log_verbose("Wayland: <%d> (set_timing) %s %dx%d%s %.3fHz on %s\n", m_id, existing ? "selecting" : "setting",
		mode->hactive, mode->vactive, mode->interlace ? "i" : "", mode->vfreq, m_head->name.c_str());

	if (!apply(mode, existing))
	{
		log_error("Wayland: <%d> (set_timing) [ERROR] the compositor rejected the mode\n", m_id);
		return false;
	}

	// Check the mode the compositor reports as current
	wayland_mode *current = m_head->current_mode;
	bool applied = current != nullptr && current == existing;
	if (!applied && current != nullptr && current->has_timings && m_custom_timings)
	{
		wl_timings t;
		modeline_to_timings(mode, &t);
		applied = same_timings(&current->timings, &t);
	}
	if (!applied)
	{
		if (current != nullptr && current->has_timings)
		{
			const wl_timings *c = &current->timings;
			log_error("Wayland: <%d> (set_timing) [ERROR] the compositor applied other timings: %.6f %d %d %d %d %d %d %d %d flags 0x%x\n", m_id,
				c->clock / 1000.0, c->hdisplay, c->hsync_start, c->hsync_end, c->htotal, c->vdisplay, c->vsync_start, c->vsync_end, c->vtotal, c->flags);
		}
		else
			log_error("Wayland: <%d> (set_timing) [ERROR] the compositor didn't apply the mode\n", m_id);
		return false;
	}

	if (m_custom_timings && existing == nullptr)
	{
		wl_timings t;
		modeline_to_timings(mode, &t);

		// Keep track of the mode we just created
		wayland_mode *m = find_mode(&t, false);
		bool known = false;
		for (auto &c : m_created)
			known |= same_timings(&c, &t);
		if (m != nullptr && !known && (is_sr_mode(m) || m->custom))
			m_created.push_back(t);
	}

	if (m_custom_timings && m_proto == PROTO_WLR)
		collect_created();
	else if (m_custom_timings)
	{
		// KDE: unused modes were dropped along with the new one, forget them
		for (auto it = m_created.begin(); it != m_created.end(); )
			if (find_mode(&*it, true) == nullptr)
				it = m_created.erase(it);
			else
				++it;
	}

	return true;
}

//============================================================
//  wayland_timing::get_timing
//============================================================

bool wayland_timing::get_timing(modeline *mode)
{
	if (m_video_modes_position == 0 && !sync())
		return false;

	if (m_head == nullptr || m_video_modes_position >= m_head->modes.size())
	{
		// End of list
		m_video_modes_position = 0;
		return true;
	}

	wayland_mode *m = m_head->modes[m_video_modes_position++];
	mode->platform_data = m_video_modes_position - 1;

	if (m->has_timings)
	{
		const wl_timings *t = &m->timings;
		mode->pclock     = (uint64_t)t->clock * 1000;
		mode->hactive    = t->hdisplay;
		mode->hbegin     = t->hsync_start;
		mode->hend       = t->hsync_end;
		mode->htotal     = t->htotal;
		mode->vactive    = t->vdisplay;
		mode->vbegin     = t->vsync_start;
		mode->vend       = t->vsync_end;
		mode->vtotal     = t->vtotal;
		mode->interlace  = (t->flags & WL_FLAG_INTERLACE) ? 1 : 0;
		mode->doublescan = (t->flags & WL_FLAG_DBLSCAN) ? 1 : 0;
		mode->hsync      = (t->flags & WL_FLAG_PHSYNC) ? 1 : 0;
		mode->vsync      = (t->flags & WL_FLAG_PVSYNC) ? 1 : 0;
		mode->hfreq      = (double)mode->pclock / mode->htotal;
		mode->vfreq      = mode->hfreq / mode->vtotal * (mode->interlace ? 2 : 1) / (mode->doublescan ? 2 : 1);
	}
	else
	{
		mode->hactive = m->width;
		mode->vactive = m->height;
		mode->vfreq   = m->refresh / 1000.0;
	}

	mode->width   = m->width;
	mode->height  = m->height;
	mode->refresh = (m->refresh + 500) / 1000;

	mode->type |= CUSTOM_VIDEO_TIMING_WAYLAND;
	if (m == m_head->current_mode)
		mode->type |= MODE_DESKTOP;

	if (is_sr_mode(m))
		log_verbose("Wayland: <%d> (get_timing) [WARNING] modeline %s detected\n", m_id, m->name.c_str());

	return true;
}
