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
	zwlr_output_mode_v1 *obj;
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

	private:
		int m_id = 0;
		char m_device_name[32];

		wl_display *m_display = nullptr;
		wl_registry *m_registry = nullptr;
		zwlr_output_manager_v1 *m_manager = nullptr;
		uint32_t m_manager_version = 0;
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
		wayland_mode *find_mode(const wl_timings *t, bool sr_only);
		bool remove_mode(wayland_mode *mode);
		void collect_created();
};

#endif
