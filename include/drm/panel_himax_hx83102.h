/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _DRM_PANEL_HIMAX_HX83102_H
#define _DRM_PANEL_HIMAX_HX83102_H

#include <linux/types.h>

struct drm_panel;

#if IS_ENABLED(CONFIG_DRM_PANEL_HIMAX_HX83102)
void hx83102_panel_set_keep_alive(struct drm_panel *panel, bool keep_alive);
#else
static inline void hx83102_panel_set_keep_alive(struct drm_panel *panel,
						bool keep_alive)
{
}
#endif

#endif /* _DRM_PANEL_HIMAX_HX83102_H */
