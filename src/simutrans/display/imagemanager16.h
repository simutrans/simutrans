/*
 * This file is part of the Simutrans project under the Artistic License.
 * (see LICENSE.txt)
 */

#ifndef IMAGEMANAGER_H
#define IMAGEMANAGER_H

#include "../descriptor/image.h"
#include "../simconst.h"
#include "../simtypes.h"

struct img_t {
	sint16 x; // current (zoomed) min x offset
	sint16 y; // current (zoomed) min y offset
	sint16 w; // current (zoomed) width
	sint16 h; // current (zoomed) height
	PIXVAL* data;
};

#define TRANSPARENT_RUN (0x8000u)

class imagemanager_t {
public:
	static void calc_base_pal_from_night_shift(const int night);

	static void set_player_color_scheme(const int player, const uint8 col1, const uint8 col2);

	static void set_light_color(int light_idx, rgb888_t day_colour, rgb888_t night_colour);

	static image_id register_image(const image_t *image_in);

	// force a certain size on a image (for rescaling tool images)
	static void fit_img_to_width(const image_id n, sint16 new_w);

	// base image (might be zoomed for unzoomable images)
	static img_t* get_base_image_size(image_id id);

	// attention, pointer is random
	static img_t* get_image_size(image_id id);

	static img_t* get_base_image(image_id id, uint8 player_nr);

	// always recoded image (zoomed, daynight)
	static img_t* get_image(image_id id, uint8 player_nr);

	static uint32 get_count();

	static void free_all_images_above(image_id above);

	static void recode();

	static void rezoom();

	static void init();
	static void exit();
	static bool is_ready();
};

#endif
