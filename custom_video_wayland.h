/**************************************************************

   custom_video_wayland.h - Linux Wayland video management layer

   ---------------------------------------------------------

   Switchres   Modeline generation engine for emulation

   License     GPL-2.0+
   Copyright   2010-2021 Chris Kennedy, Antonio Giner,
                         Alexandre Wodarczyk, Gil Delescluse

 **************************************************************/

#ifndef __CUSTOM_VIDEO_WAYLAND__
#define __CUSTOM_VIDEO_WAYLAND__

#include <vector>
#include <string>
#include "custom_video.h"

struct wl_display;
struct wl_registry;
struct zwlr_output_manager_v1;
struct zwlr_output_head_v1;
struct zwlr_output_mode_v1;
struct kde_output_management_v2;
struct kde_output_device_v2;
struct kde_output_device_mode_v2;
struct kde_output_configuration_v2;
union wl_argument;

// Detailed timings as exchanged with the compositor, DRM units (kHz, DRM_MODE_FLAG_*)
typedef struct wl_timings
{
	uint32_t clock;
	uint32_t hdisplay, hsync_start, hsync_end, htotal;
	uint32_t vdisplay, vsync_start, vsync_end, vtotal;
	uint32_t flags;
} wl_timings;

struct wayland_head;

typedef struct wayland_mode
{
	zwlr_output_mode_v1 *obj;       // wlr-output-management
	kde_output_device_mode_v2 *kobj; // kde-output-management
	bool custom;                     // KDE custom mode
	wayland_head *head;
	int width, height;
	int refresh; // mHz
	bool preferred;
	bool has_timings;
	wl_timings timings;
	std::string name;
} wayland_mode;

typedef struct wayland_head
{
	zwlr_output_head_v1 *obj;
	kde_output_device_v2 *kobj;
	std::string name;
	bool enabled;
	int x, y;
	int transform;
	double scale;
	wayland_mode *current_mode;
	std::vector<wayland_mode *> modes;
} wayland_head;

class wayland_timing : public custom_video
{
	public:
		wayland_timing(char *device_name, custom_video_settings *vs);
		~wayland_timing();
		const char *api_name() { return "WAYLAND"; }
		int caps() { return CUSTOM_VIDEO_CAPS_ADD; }
		bool init();

		bool add_mode(modeline *mode);
		bool delete_mode(modeline *mode);
		bool update_mode(modeline *mode);
		bool process_modelist(std::vector<modeline *>);

		bool get_timing(modeline *mode);
		bool set_timing(modeline *mode);

		// Protocol event sinks, public for the C listeners
		void on_global(wl_registry *registry, uint32_t name, const char *interface, uint32_t version);
		void on_head(zwlr_output_head_v1 *obj);
		void on_head_finished(wayland_head *head);
		void on_mode(wayland_head *head, zwlr_output_mode_v1 *obj);
		void on_mode_finished(wayland_mode *mode);
		void on_done(uint32_t serial);
		void on_config_result(int result);
		void kde_on_device(kde_output_device_v2 *obj);
		void kde_device_event(wayland_head *head, const char *event, union wl_argument *args);
		void kde_mode_event(wayland_mode *mode, const char *event, union wl_argument *args);

	private:
		int m_id = 0;
		char m_device_name[32];

		wl_display *m_display = nullptr;
		wl_registry *m_registry = nullptr;
		zwlr_output_manager_v1 *m_manager = nullptr;
		uint32_t m_manager_version = 0;
		kde_output_management_v2 *m_kde_manager = nullptr;
		uint32_t m_kde_version = 0, m_kde_device_version = 0;
		enum { PROTO_NONE, PROTO_WLR, PROTO_KDE } m_proto = PROTO_NONE;
		bool m_custom_timings = false;
		uint32_t m_serial = 0;
		bool m_done = false;
		int m_config_result = 0;

		std::vector<wayland_head *> m_heads;
		wayland_head *m_head = nullptr;
		std::string m_head_name;

		size_t m_video_modes_position = 0;

		// SR- modes created by this instance, removed once no longer used
		std::vector<wl_timings> m_created;

		bool sync();
		wayland_head *find_head();
		wayland_mode *find_mode(modeline *mode);
		bool apply(modeline *mode, wayland_mode *existing);
		bool apply_wlr(modeline *mode, wayland_mode *existing);
		bool apply_kde(modeline *mode, wayland_mode *existing);
		bool kde_commit(kde_output_configuration_v2 *config);
		bool kde_set_custom_modes(const wl_timings *add, wayland_mode *exclude);
		bool owned(const wayland_mode *mode);
		void destroy_mode(wayland_mode *mode);
		wayland_mode *find_mode(const wl_timings *t, bool sr_only);
		bool remove_mode(wayland_mode *mode);
		void collect_created();
};

#endif
