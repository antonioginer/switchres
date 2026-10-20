/**************************************************************

   drm_lease.h - DRM lease through wp-drm-lease-v1

   ---------------------------------------------------------

   Switchres   Modeline generation engine for emulation

   License     GPL-2.0+
   Copyright   2010-2021 Chris Kennedy, Antonio Giner,
                         Alexandre Wodarczyk, Gil Delescluse

 **************************************************************/

#ifndef __DRM_LEASE__
#define __DRM_LEASE__

#include <string>
#include <vector>

struct wl_display;
struct wl_registry;
struct wp_drm_lease_device_v1;
struct wp_drm_lease_connector_v1;
struct wp_drm_lease_v1;

// Leases a connector from the Wayland compositor. The lease fd is a DRM fd
// which is master over the leased connector, its CRTC and its plane only: it
// is used like a DRM device fd opened as master, without being master of the
// whole device. The lease lasts until release() or until the compositor
// revokes it.
class drm_lease
{
	public:
		drm_lease() {};
		~drm_lease() { release(); };

		// Lease the connector of this name ("auto" or "": the first offered).
		// Returns the lease fd, or -1.
		int acquire(const char *connector_name);
		void release();

		bool revoked();
		const char *connector_name() { return m_connector_name.c_str(); }

		// Event sinks
		struct device
		{
			drm_lease *lease;
			struct wp_drm_lease_device_v1 *obj;
			bool done;
		};
		struct connector
		{
			device *dev;
			struct wp_drm_lease_connector_v1 *obj;
			std::string name;
			bool withdrawn;
		};
		std::vector<device *> m_devices;
		std::vector<connector *> m_connectors;
		int m_fd = -1;
		bool m_finished = false;

	private:
		struct wl_display *m_display = nullptr;
		struct wl_registry *m_registry = nullptr;
		struct wp_drm_lease_v1 *m_lease = nullptr;
		std::string m_connector_name;
};

#endif
