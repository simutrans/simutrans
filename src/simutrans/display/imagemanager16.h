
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

class imagemanager_t {
public:
	static image_id register_image(const image_t *image_in);

	static void fit_img_to_width(const image_id n, sint16 new_w);

	// attention, pointer is random
	static img_t* get_image_size(image_id id);

	// base image (might be zoomed for unzoomable images)
	static img_t* get_base_image(image_id id);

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
