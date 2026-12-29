/*
 * This file is part of the Simutrans project under the Artistic License.
 * (see LICENSE.txt)
 */

#include <cmath>

#include "../simtypes.h"
#include "../simdebug.h"

#include "../tpl/vector_tpl.h"
#include "../dataobj/environment.h"

#include "simgraph.h"
#include "simgraph_palette.h"
#include "simgraph16.h"

#include "imagemanager16.h"

#ifdef MULTI_THREAD
// currently just redrawing/rezooming
static pthread_mutex_t rezoom_img_mutex[MAX_THREADS];
static pthread_mutex_t recode_img_mutex;
#include "../utils/simthread.h"
#endif

/******************** color functions *****************************/

/*
 * mapping tables for RGB 555 to actual output format
 * plus the special (player, day&night) colors appended
 *
 * 0x0000 - 0x7FFF: RGB colors
 * 0x8000 - 0x800F: Player colors
 * 0x8010 - 0x001F: Day&Night special colors
 * There are also transparent colors in 31 transparency levels
 * The following transparent colors are not in the colortable
 * 0x0x83F3 - 0xFFA1: 3 4 3 RGB transparent colors in 31 transparency levels
 */
PIXVAL rgbmap_day_night[RGBMAPSIZE];

/*
 * same as rgbmap_day_night, but always daytime colors
 */
static PIXVAL rgbmap_all_day[RGBMAPSIZE];

/*
 * mapping table for special-colors (AI player colors)
 * to actual output format - day&night mode
 * 16 sets of 16 colors
 */
PIXVAL specialcolormap_day_night[256];


/*
 * mapping table for special-colors (AI player colors)
 * to actual output format - all day mode
 * 16 sets of 16 colors
 */
PIXVAL specialcolormap_all_day[256];


#define TRANSPARENT_RUN (0x8000u)

#define PIXVAL_SPECIAL_COLOR_START (0x8000)
#define PIXVAL_TRANSPARENT_SPECIAL_START (0x8020)
#define PIXVAL_TRANSPARENT_RGB343_START (0x8020+(31*31))
#define PIXVAL_TRANSPARENT_END (0x8020+(31*31)+(1024*31))

static int light_level = 0;

/*
 * special colors during nighttime
 */
static rgb888_t display_night_lights[LIGHT_COUNT] = {
	{ 0xD3, 0xC3, 0x80 }, // Dark windows, lit yellowish at night
	{ 0x80, 0xC3, 0xD3 }, // Lighter windows, lit blueish at night
	{ 0xFF, 0xFF, 0x53 }, // Yellow light
	{ 0xFF, 0x21, 0x1D }, // Red light
	{ 0x01, 0xDD, 0x01 }, // Green light
	{ 0x6B, 0x6B, 0x6B }, // Non-darkening grey 1 (menus)
	{ 0x9B, 0x9B, 0x9B }, // Non-darkening grey 2 (menus)
	{ 0xB3, 0xB3, 0xB3 }, // non-darkening grey 3 (menus)
	{ 0xC9, 0xC9, 0xC9 }, // Non-darkening grey 4 (menus)
	{ 0xDF, 0xDF, 0xDF }, // Non-darkening grey 5 (menus)
	{ 0xFF, 0xFF, 0xE3 }, // Nearly white light at day, yellowish light at night
	{ 0xD3, 0xC3, 0x80 }, // Windows, lit yellow
	{ 0xD3, 0xC3, 0x80 }, // Windows, lit yellow
	{ 0xE1, 0x00, 0xE1 }, // purple light for signals
	{ 0x01, 0x01, 0xFF }  // blue light
};

// offsets of first and second company color
static uint8 player_offsets[MAX_PLAYER_COUNT][2];

static uint8 player_night = 0xFF;
static uint8 player_day = 0xFF;


const PIXVAL *activate_player_color(sint8 player_nr, bool daynight)
{
	// caches the last settings
	if (!daynight) {
		if (player_day != player_nr) {
			int i;
			player_day = player_nr;
			for (i = 0; i < 8; i++) {
				rgbmap_all_day[0x8000 + i] = specialcolormap_all_day[player_offsets[player_day][0] + i];
				rgbmap_all_day[0x8008 + i] = specialcolormap_all_day[player_offsets[player_day][1] + i];
			}
		}
		return rgbmap_all_day;
	}
	else {
		// changing color table
		if (player_night != player_nr) {
			int i;
			player_night = player_nr;
			for (i = 0; i < 8; i++) {
				rgbmap_day_night[0x8000 + i] = specialcolormap_day_night[player_offsets[player_night][0] + i];
				rgbmap_day_night[0x8008 + i] = specialcolormap_day_night[player_offsets[player_night][1] + i];
			}
		}
		return rgbmap_day_night;
	}
}

inline static PIXVAL rgb_to_pixval(rgb888_t col)
{
	return ((col.r & 0xF8) << 8) | ((col.g & 0xFC) << 3) | (col.b >> 3);
}

static int night_shift = -1;

void imagemanager_t::calc_base_pal_from_night_shift(const int night)
{
	if (night == night_shift) {
		return;
	}

	const int night2 = min(night, 4);
	const int day = 4 - night2;
	unsigned int i;
	night_shift = night;

	// constant multiplier 0,66 - dark night  255 will drop to 49, 55 to 10
	//                     0,7  - dark, but all is visible     61        13
	//                     0,73                                72        15
	//                     0,75 - quite bright                 80        17
	//                     0,8    bright                      104        22

	const double RG_night_multiplier = pow(0.75, night) * ((light_level + 8.0) / 8.0);
	const double B_night_multiplier = pow(0.83, night) * ((light_level + 8.0) / 8.0);

	for (i = 0; i < 0x8000; i++) {
		// (1<<15) this is total no of all possible colors in RGB555)
		// RGB 555 input
		int R = (i & 0x7C00) >> 7;
		int G = (i & 0x03E0) >> 2;
		int B = (i & 0x001F) << 3;
		// lines generate all possible colors in 555RGB code - input
		// however the result is in 888RGB - 8bit per channel

		R = (int)(R * RG_night_multiplier);
		G = (int)(G * RG_night_multiplier);
		B = (int)(B * B_night_multiplier);

		rgbmap_day_night[i] = rgb_to_pixval({ (uint8)R, (uint8)G, (uint8)B });
	}

	// again the same but for transparent colors
	for (i = 0; i < 0x0400; i++) {
		// RGB 343 input
		int R = (i & 0x0380) >> 2;
		int G = (i & 0x0078) << 1;
		int B = (i & 0x0007) << 5;
#if 0	// Transparent colors darken a dark landscape => so we do not touch them
		// lines generate all possible colors in 343RGB code - input
		// however the result is in 888RGB - 8bit per channel
		R = (int)(R * RG_night_multiplier);
		G = (int)(G * RG_night_multiplier);
		B = (int)(B * B_night_multiplier);
#endif
		PIXVAL color = rgb_to_pixval({ (uint8)R, (uint8)G, (uint8)B });
		rgbmap_day_night[0x8000 + MAX_PLAYER_COUNT + LIGHT_COUNT + i] = color;
	}

	// player color map (and used for map display etc.)
	for (i = 0; i < SPECIAL_COLOR_COUNT; i++) {
		const int R = (int)(special_pal[i].r * RG_night_multiplier);
		const int G = (int)(special_pal[i].g * RG_night_multiplier);
		const int B = (int)(special_pal[i].b * B_night_multiplier);

		specialcolormap_day_night[i] = rgb_to_pixval({ (uint8)R, (uint8)G, (uint8)B });
	}

	// special light colors (actually, only non-darkening greys should be used)
	for (i = 0; i < LIGHT_COUNT; i++) {
		specialcolormap_day_night[SPECIAL_COLOR_COUNT + i] = rgb_to_pixval(display_day_lights[i]);
	}

	// init with black for forbidden colors
	for (i = SPECIAL_COLOR_COUNT + LIGHT_COUNT; i < 256; i++) {
		specialcolormap_day_night[i] = 0;
	}

	// default player colors
	for (i = 0; i < 8; i++) {
		rgbmap_day_night[0x8000 + i] = specialcolormap_day_night[player_offsets[0][0] + i];
		rgbmap_day_night[0x8008 + i] = specialcolormap_day_night[player_offsets[0][1] + i];
	}
	player_night = 0;

	// Lights
	for (i = 0; i < LIGHT_COUNT; i++) {
		const int day_R = display_day_lights[i].r;
		const int day_G = display_day_lights[i].g;
		const int day_B = display_day_lights[i].b;

		const int night_R = display_night_lights[i].r;
		const int night_G = display_night_lights[i].g;
		const int night_B = display_night_lights[i].b;

		const int R = (day_R * day + night_R * night2) >> 2;
		const int G = (day_G * day + night_G * night2) >> 2;
		const int B = (day_B * day + night_B * night2) >> 2;

		PIXVAL color = rgb_to_pixval({ (uint8)max(R,0), (uint8)max(G,0), (uint8)max(B,0) });
		rgbmap_day_night[0x8000 + MAX_PLAYER_COUNT + i] = color;
	}

	// convert to RGB xxx
	imagemanager_t::recode();
	gfx->mark_screen_dirty();
}


// set first and second company color for player
void imagemanager_t::set_player_color_scheme(const int player, const uint8 col1, const uint8 col2)
{
	if (player_offsets[player][0] != col1 || player_offsets[player][1] != col2) {
		// set new player colors
		player_offsets[player][0] = col1;
		player_offsets[player][1] = col2;

		if (player == player_day || player == player_night) {
			// and recalculate map (and save it)
			calc_base_pal_from_night_shift(0);
			memcpy(rgbmap_all_day, rgbmap_day_night, RGBMAPSIZE * sizeof(PIXVAL));
			if (night_shift != 0) {
				calc_base_pal_from_night_shift(night_shift);
			}
			// calc_base_pal_from_night_shift resets player_night to 0
			player_day = player_night;
		}

		imagemanager_t::recode();
		gfx->mark_screen_dirty();
	}
}

void imagemanager_t::set_light_color(int light_idx, rgb888_t day_colour, rgb888_t night_colour)
{
	display_day_lights[light_idx] = day_colour;
	display_night_lights[light_idx] = night_colour;
}

/*********************************** image functions ********************************/

// Flags for recoding
#define FLAG_HAS_PLAYER_COLOR (1)
#define FLAG_HAS_TRANSPARENT_COLOR (2)
#define FLAG_ZOOMABLE (4)
#define FLAG_REZOOM (8)
#define FLAG_DAY_RECODED (16)


struct imd {
	img_t img;
	img_t base;

	uint8 zoom_factor;	// current zoom factor
	uint8 recode_flags;
	uint16 player_flags; // bit # is player number, ==1 cache image needs recoding
	uint16 base_player_flags; // Same for base images

	// since only few images have actually player color, we save some byte ...
	// this contained the cached recoded images
	union {
		PIXVAL** player_data;
		PIXVAL *recoded_data;
	};

	// all daylight unzoomed variants
	union {
		PIXVAL** base_player_data;
		PIXVAL* base_recoded_data;
	};

	STORED_PIXVAL* zoom_data; // zoomed original data, stored space
	uint32 zoom_len;    // current zoom image data size (used for allocation purposes only)

	STORED_PIXVAL* base_data; // original image data, stored space
	uint32 base_len;    // current base image data size
};

vector_tpl<imd> images;
static bool image_manager_ready = false;


PIXVAL pixval_to_rgb343(PIXVAL rgb)
{
	//         msb          lsb
	// rgb555: xrrrrrgggggbbbbb
	// rgb565: rrrrrggggggbbbbb
	// rgb343:       rrrggggbbb
#ifdef RGB555
	return ((rgb >> 5) & 0x0380) | ((rgb >> 3) & 0x0078) | ((rgb >> 2) & 0x07);
#else
	return ((rgb >> 6) & 0x0380) | ((rgb >> 4) & 0x0078) | ((rgb >> 2) & 0x07);
#endif
}


/**
 * Convert a certain image data to actual output data
 */
static void recode_img_src_target(scr_coord_val h, PIXVAL* src, PIXVAL* target, const PIXVAL *rgbmap)
{
	if (h > 0) {
		do {
			uint16 runlen = *target++ = *src++;
			// decode rows
			do {
				// clear run is always ok
				runlen = *target++ = *src++;
				if (runlen & TRANSPARENT_RUN) {
					runlen &= ~TRANSPARENT_RUN;
					while (runlen--) {
						// transparent colors are darkened via lookup in the blend loop
						*target++ = *src++;
					}
				}
				else {
					// now just convert the color pixels
					while (runlen--) {
						*target++ = rgbmap[*src++];
					}
				}
				// next clear run or zero = end
			} while ((runlen = *target++ = *src++));
		} while (--h);
	}
}


/**
 * Handles the conversion of an image to the output color
 */
static void recode_img(const image_id n, const sint8 player_nr, bool daynight)
{
	// may this image be zoomed
	imd& im = images[n];
#ifdef MULTI_THREAD
	pthread_mutex_lock(&recode_img_mutex);
	if ((im.player_flags & (1 << player_nr)) == 0) {
		// other thread did already the re-code...
		pthread_mutex_unlock(&recode_img_mutex);
		return;
	}
#endif
	if (im.recode_flags & FLAG_HAS_PLAYER_COLOR  &&  im.player_data == NULL) {
		im.player_data = (PIXVAL**)MALLOCN(PIXVAL*, MAX_PLAYER_COUNT);
		memset(im.player_data, 0, sizeof(PIXVAL*) * MAX_PLAYER_COUNT);
	}

	PIXVAL* src = im.zoom_data ? im.zoom_data : im.base_data;
	PIXVAL* &dest = (im.recode_flags&FLAG_HAS_PLAYER_COLOR) ? im.player_data[player_nr] : im.recoded_data;
	if (dest == NULL) {
		dest = MALLOCN(PIXVAL, im.zoom_data ? im.zoom_len : im.base_len);
	}
	// contains now the player color ...
	recode_img_src_target(im.img.h, src, dest, activate_player_color(player_nr, daynight));
	im.player_flags &= ~(1 << player_nr);
#ifdef MULTI_THREAD
	pthread_mutex_unlock(&recode_img_mutex);
#endif
}

// recode base img to daylight colors
static void recode_base_img(const image_id n, const sint8 player_nr)
{
	// may this image be zoomed
	imd& im = images[n];
#ifdef MULTI_THREAD
	pthread_mutex_lock(&recode_img_mutex);
	if ((im.base_player_flags & (1 << player_nr)) == 0) {
		// other thread did already the re-code...
		pthread_mutex_unlock(&recode_img_mutex);
		return;
	}
#endif
	bool use_multiplayer = im.recode_flags & FLAG_HAS_PLAYER_COLOR;
	if (use_multiplayer && im.base_player_data == NULL) {
		im.base_player_data = (PIXVAL**)MALLOCN(PIXVAL*, MAX_PLAYER_COUNT);
		memset(im.base_player_data, 0, sizeof(PIXVAL*) * MAX_PLAYER_COUNT);
	}
	bool use_zoomed = im.zoom_data && !(im.recode_flags & FLAG_ZOOMABLE);	// zoomed as base!
	PIXVAL* src = use_zoomed ? im.zoom_data : im.base_data;
	sint16 h = use_zoomed ? im.img.h : im.base.h;
	uint32 len = use_zoomed ? im.zoom_len : im.base_len;
	PIXVAL*& dest = use_multiplayer ? im.base_player_data[player_nr] : im.base_recoded_data;
	if (dest == NULL) {
		dest = MALLOCN(PIXVAL, len);
	}
	// contains now the player color for day ...
	recode_img_src_target(h, src, dest, activate_player_color(player_nr, false));
	im.base_player_flags &= ~(1 << player_nr);
#ifdef MULTI_THREAD
	pthread_mutex_unlock(&recode_img_mutex);
#endif
}


// for zoom out
#define SumSubpixel(p) \
	if(*(p)<255  &&  valid<255) { \
	if(*(p)==1) { valid = 255; r = g = b = 0; } else { valid ++; } /* mark special colors */\
		r += (p)[1]; \
		g += (p)[2]; \
		b += (p)[3]; \
	}


/*
 * Static buffers for rezoom_img()
 */
static uint8* rezoom_baseimage[MAX_THREADS];
static PIXVAL* rezoom_baseimage2[MAX_THREADS];
static size_t rezoom_size[MAX_THREADS];


// recode 4*bytes into PIXVAL
PIXVAL inline compress_pixel(uint8* p)
{
	return (((p[0] == 1 ? 0x8000 : 0) | p[1]) + (((uint16)p[2]) << 5) + (((uint16)p[3]) << 10));
}

// recode 4*bytes into PIXVAL, respect transparency
PIXVAL inline compress_pixel_transparent(uint8* p)
{
	return p[0] == 255 ? 0x73FE : compress_pixel(p);
}

// zoom-in pixel taking color of above/below and transparency of diagonal neighbor into account
PIXVAL inline zoomin_pixel(uint8* p, uint8* pab, uint8* prl, uint8* pdia)
{
	if (p[0] == 255) {
		if ((pab[0] | prl[0] | pdia[0]) == 255) {
			return 0x73FE; // pixel and one neighbor transparent -> return transparent
		}
		// pixel transparent but all three neighbors not -> interpolate
		uint8 valid = 0;
		uint8 r = 0, g = 0, b = 0;
		SumSubpixel(pab);
		SumSubpixel(prl);
		if (valid == 0) {
			return 0x73FE;
		}
		else if (valid == 255) {
			return (0x8000 | r) + (((uint16)g) << 5) + (((uint16)b) << 10);
		}
		else {
			return (r / valid) + (((uint16)(g / valid)) << 5) + (((uint16)(b / valid)) << 10);
		}
	}
	else {
		if ((pab[0] & prl[0] & pdia[0]) != 255) {
			// pixel and one neighbor not transparent
			return compress_pixel(p);
		}
		return 0x73FE;
	}
}


/**
 * Convert base image data to actual image size
 * Uses averages of all sampled points to get the "real" value
 * Blurs a bit
 */
static void rezoom_img(const image_id n, const uint8 zoom_factor)
{
	imd& img = images[n];
	img.zoom_factor = zoom_factor;
	// may this image be zoomed
	if (img.base.h > 0) {
#ifdef MULTI_THREAD
		pthread_mutex_lock(&rezoom_img_mutex[n % env_t::num_threads]);
		if ((img.recode_flags & FLAG_REZOOM) == 0) {
			// other routine did already the re-zooming ...
			pthread_mutex_unlock(&rezoom_img_mutex[n % env_t::num_threads]);
			return;
		}
#endif
		// we may need night conversion afterwards
		img.player_flags = 0xFFFF; // recode all player colors
		if ((img.recode_flags & FLAG_ZOOMABLE) == 0) {
			img.base_player_flags = 0xFFFF; // recode all base player colors
		}

		//  we recalculate the len (since it may be larger than before)
		// thus we have to free the old caches
		if (img.zoom_data != NULL) {
			free(img.zoom_data);
			img.zoom_data = NULL;
		}
		// free all cached recoded data if there are
		if (img.player_data) {
			if (img.recode_flags & FLAG_HAS_PLAYER_COLOR) {
				for (uint8 i = 0; i < MAX_PLAYER_COUNT; i++) {
					if (img.player_data[i] != NULL) {
						free(img.player_data[i]);
						img.player_data[i] = NULL;
					}
				}
			}
			else {
				free(img.recoded_data);
				img.recoded_data = NULL;
			}
		}
		// just restore original size?
		if (zoom_factor == ZOOM_NEUTRAL || (img.recode_flags & FLAG_ZOOMABLE) == 0) {
			// this we can do be a simple copy ...
			img.img.x = img.base.x;
			img.img.w = img.base.w;
			img.img.y = img.base.y;
			img.img.h = img.base.h;
			img.recode_flags &= ~FLAG_REZOOM;
#ifdef MULTI_THREAD
			pthread_mutex_unlock(&rezoom_img_mutex[n % env_t::num_threads]);
#endif
			return;
		}

		// now we want to downsize the image
		// just divide the sizes
		img.img.x = (img.base.x * g_simgraph16.zoom_num[zoom_factor]) / g_simgraph16.zoom_den[zoom_factor];
		img.img.y = (img.base.y * g_simgraph16.zoom_num[zoom_factor]) / g_simgraph16.zoom_den[zoom_factor];
		img.img.w = (img.base.w * g_simgraph16.zoom_num[zoom_factor]) / g_simgraph16.zoom_den[zoom_factor];
		img.img.h = (img.base.h * g_simgraph16.zoom_num[zoom_factor]) / g_simgraph16.zoom_den[zoom_factor];

		if (img.img.h > 0 && img.img.w > 0) {
			// just recalculate the image in the new size
			PIXVAL* src = img.base_data;
			PIXVAL* dest = NULL;
			// embed the baseimage in an image with margin ~ remainder
			const sint16 x_rem = (img.base.x * g_simgraph16.zoom_num[zoom_factor]) % g_simgraph16.zoom_den[zoom_factor];
			const sint16 y_rem = (img.base.y * g_simgraph16.zoom_num[zoom_factor]) % g_simgraph16.zoom_den[zoom_factor];
			const sint16 xl_margin = max(x_rem, 0);
			const sint16 xr_margin = max(-x_rem, 0);
			const sint16 yl_margin = max(y_rem, 0);
			const sint16 yr_margin = max(-y_rem, 0);
			// baseimage top-left  corner is at (xl_margin, yl_margin)
			// ...       low-right corner is at (xr_margin, yr_margin)

			sint32 orgzoomwidth = ((img.base.w + g_simgraph16.zoom_den[zoom_factor] - 1) / g_simgraph16.zoom_den[zoom_factor]) * g_simgraph16.zoom_den[zoom_factor];
			sint32 newzoomwidth = (orgzoomwidth * g_simgraph16.zoom_num[zoom_factor]) / g_simgraph16.zoom_den[zoom_factor];
			sint32 orgzoomheight = ((img.base.h + g_simgraph16.zoom_den[zoom_factor] - 1) / g_simgraph16.zoom_den[zoom_factor]) * g_simgraph16.zoom_den[zoom_factor];
			sint32 newzoomheight = (orgzoomheight * g_simgraph16.zoom_num[zoom_factor]) / g_simgraph16.zoom_den[zoom_factor];

			// we will unpack, re-sample, pack it

			// thus the unpack buffer must at least fit the window => find out maximum size
			// Note: This value is certainly way bigger than the average size we'll get,
			// but it's the worst scenario possible, a succession of solid - transparent - solid - transparent
			// pattern.
			// This would encode EACH LINE as:
			// 0x0000 (0 transparent) 0x0001 PIXWORD 0x0001 (every 2 pixels, 3 words) 0x0000 (EOL)
			// The extra +1 is to make sure we cover divisions with module != 0
			// We end with an over sized buffer for the normal usage, but since it's re-used for all re-zooms,
			// it's not performance critical and we are safe from all possible inputs.

			size_t new_size = (((newzoomwidth * 3) / 2) + 1 + 2) * newzoomheight * sizeof(PIXVAL);
			size_t unpack_size = (xl_margin + orgzoomwidth + xr_margin) * (yl_margin + orgzoomheight + yr_margin) * 4;
			if (unpack_size > new_size) {
				new_size = unpack_size;
			}
			new_size = ((new_size * 128) + 127) / 128; // enlarge slightly to try and keep buffers on their own cacheline for multithreaded access. A portable aligned_alloc would be better.
			if (rezoom_size[n % env_t::num_threads] < new_size) {
				free(rezoom_baseimage2[n % env_t::num_threads]);
				free(rezoom_baseimage[n % env_t::num_threads]);
				rezoom_size[n % env_t::num_threads] = new_size;
				rezoom_baseimage[n % env_t::num_threads] = MALLOCN(uint8, new_size);
				rezoom_baseimage2[n % env_t::num_threads] = reinterpret_cast<PIXVAL*>(MALLOCN(uint8, new_size));
			}
			memset(rezoom_baseimage[n % env_t::num_threads], 255, new_size); // fill with invalid data to mark transparent regions

			// index of top-left corner
			uint32 baseoff = 4 * (yl_margin * (xl_margin + orgzoomwidth + xr_margin) + xl_margin);
			sint32 basewidth = xl_margin + orgzoomwidth + xr_margin;

			// now: unpack the image
			for (sint32 y = 0; y < img.base.h; ++y) {
				uint16 runlen;
				uint8* p = rezoom_baseimage[n % env_t::num_threads] + baseoff + y * (basewidth * 4);

				// decode line
				runlen = *src++;
				do {
					// clear run
					p += (runlen & ~TRANSPARENT_RUN) * 4;
					// color pixel
					runlen = (*src++) & ~TRANSPARENT_RUN;
					while (runlen--) {
						// get rgb components
						PIXVAL s = *src++;
						*p++ = (s >> 15);
						*p++ = (s & 31);
						s >>= 5;
						*p++ = (s & 31);
						s >>= 5;
						*p++ = (s & 31);
					}
					runlen = *src++;
				} while (runlen != 0);
			}

			// now we have the image, we do a repack then
			dest = rezoom_baseimage2[n % env_t::num_threads];
			switch (g_simgraph16.zoom_den[zoom_factor]) {
			case 1: {
				assert(g_simgraph16.zoom_num[zoom_factor] == 2);

				// first half row - just copy values, do not fiddle with neighbor colors
				uint8* p1 = rezoom_baseimage[n % env_t::num_threads] + baseoff;
				for (sint16 x = 0; x < orgzoomwidth; x++) {
					PIXVAL c1 = compress_pixel_transparent(p1 + (x * 4));
					// now set the pixel ...
					dest[x * 2] = c1;
					dest[x * 2 + 1] = c1;
				}
				// skip one line
				dest += newzoomwidth;

				for (sint16 y = 0; y < orgzoomheight - 1; y++) {
					uint8* p1 = rezoom_baseimage[n % env_t::num_threads] + baseoff + y * (basewidth * 4);
					// copy leftmost pixels
					dest[0] = compress_pixel_transparent(p1);
					dest[newzoomwidth] = compress_pixel_transparent(p1 + basewidth * 4);
					for (sint16 x = 0; x < orgzoomwidth - 1; x++) {
						uint8* px1 = p1 + (x * 4);
						// pixel at 2,2 in 2x2 superpixel
						dest[x * 2 + 1] = zoomin_pixel(px1, px1 + 4, px1 + basewidth * 4, px1 + basewidth * 4 + 4);

						// 2x2 superpixel is transparent but original pixel was not
						// preserve one pixel
						if (dest[x * 2 + 1] == 0x73FE && px1[0] != 255 && dest[x * 2] == 0x73FE && dest[x * 2 - newzoomwidth] == 0x73FE && dest[x * 2 - newzoomwidth - 1] == 0x73FE) {
							// preserve one pixel
							dest[x * 2 + 1] = compress_pixel(px1);
						}

						// pixel at 2,1 in next 2x2 superpixel
						dest[x * 2 + 2] = zoomin_pixel(px1 + 4, px1, px1 + basewidth * 4 + 4, px1 + basewidth * 4);

						// pixel at 1,2 in next row 2x2 superpixel
						dest[x * 2 + newzoomwidth + 1] = zoomin_pixel(px1 + basewidth * 4, px1 + basewidth * 4 + 4, px1, px1 + 4);

						// pixel at 1,1 in next row next 2x2 superpixel
						dest[x * 2 + newzoomwidth + 2] = zoomin_pixel(px1 + basewidth * 4 + 4, px1 + basewidth * 4, px1 + 4, px1);
					}
					// copy rightmost pixels
					dest[2 * orgzoomwidth - 1] = compress_pixel_transparent(p1 + 4 * (orgzoomwidth - 1));
					dest[2 * orgzoomwidth + newzoomwidth - 1] = compress_pixel_transparent(p1 + 4 * (orgzoomwidth - 1) + basewidth * 4);
					// skip two lines
					dest += 2 * newzoomwidth;
				}
				// last half row - just copy values, do not fiddle with neighbor colors
				p1 = rezoom_baseimage[n % env_t::num_threads] + baseoff + (orgzoomheight - 1) * (basewidth * 4);
				for (sint16 x = 0; x < orgzoomwidth; x++) {
					PIXVAL c1 = compress_pixel_transparent(p1 + (x * 4));
					// now set the pixel ...
					dest[x * 2] = c1;
					dest[x * 2 + 1] = c1;
				}
				break;
			}
			case 2:
				for (sint16 y = 0; y < newzoomheight; y++) {
					uint8* p1 = rezoom_baseimage[n % env_t::num_threads] + baseoff + ((y * g_simgraph16.zoom_den[zoom_factor] + 0 - y_rem) / g_simgraph16.zoom_num[zoom_factor]) * (basewidth * 4);
					uint8* p2 = rezoom_baseimage[n % env_t::num_threads] + baseoff + ((y * g_simgraph16.zoom_den[zoom_factor] + 1 - y_rem) / g_simgraph16.zoom_num[zoom_factor]) * (basewidth * 4);
					for (sint16 x = 0; x < newzoomwidth; x++) {
						uint8 valid = 0;
						uint8 r = 0, g = 0, b = 0;
						sint16 xreal1 = ((x * g_simgraph16.zoom_den[zoom_factor] + 0 - x_rem) / g_simgraph16.zoom_num[zoom_factor]) * 4;
						sint16 xreal2 = ((x * g_simgraph16.zoom_den[zoom_factor] + 1 - x_rem) / g_simgraph16.zoom_num[zoom_factor]) * 4;
						SumSubpixel(p1 + xreal1);
						SumSubpixel(p1 + xreal2);
						SumSubpixel(p2 + xreal1);
						SumSubpixel(p2 + xreal2);
						if (valid == 0) {
							*dest++ = 0x73FE;
						}
						else if (valid == 255) {
							*dest++ = (0x8000 | r) + (((uint16)g) << 5) + (((uint16)b) << 10);
						}
						else {
							*dest++ = (r / valid) + (((uint16)(g / valid)) << 5) + (((uint16)(b / valid)) << 10);
						}
					}
				}
				break;
			case 3:
				for (sint16 y = 0; y < newzoomheight; y++) {
					uint8* p1 = rezoom_baseimage[n % env_t::num_threads] + baseoff + ((y * g_simgraph16.zoom_den[zoom_factor] + 0 - y_rem) / g_simgraph16.zoom_num[zoom_factor]) * (basewidth * 4);
					uint8* p2 = rezoom_baseimage[n % env_t::num_threads] + baseoff + ((y * g_simgraph16.zoom_den[zoom_factor] + 1 - y_rem) / g_simgraph16.zoom_num[zoom_factor]) * (basewidth * 4);
					uint8* p3 = rezoom_baseimage[n % env_t::num_threads] + baseoff + ((y * g_simgraph16.zoom_den[zoom_factor] + 2 - y_rem) / g_simgraph16.zoom_num[zoom_factor]) * (basewidth * 4);
					for (sint16 x = 0; x < newzoomwidth; x++) {
						uint8 valid = 0;
						uint16 r = 0, g = 0, b = 0;
						sint16 xreal1 = ((x * g_simgraph16.zoom_den[zoom_factor] + 0 - x_rem) / g_simgraph16.zoom_num[zoom_factor]) * 4;
						sint16 xreal2 = ((x * g_simgraph16.zoom_den[zoom_factor] + 1 - x_rem) / g_simgraph16.zoom_num[zoom_factor]) * 4;
						sint16 xreal3 = ((x * g_simgraph16.zoom_den[zoom_factor] + 2 - x_rem) / g_simgraph16.zoom_num[zoom_factor]) * 4;
						SumSubpixel(p1 + xreal1);
						SumSubpixel(p1 + xreal2);
						SumSubpixel(p1 + xreal3);
						SumSubpixel(p2 + xreal1);
						SumSubpixel(p2 + xreal2);
						SumSubpixel(p2 + xreal3);
						SumSubpixel(p3 + xreal1);
						SumSubpixel(p3 + xreal2);
						SumSubpixel(p3 + xreal3);
						if (valid == 0) {
							*dest++ = 0x73FE;
						}
						else if (valid == 255) {
							*dest++ = (0x8000 | r) + (((uint16)g) << 5) + (((uint16)b) << 10);
						}
						else {
							*dest++ = (r / valid) | (((uint16)(g / valid)) << 5) | (((uint16)(b / valid)) << 10);
						}
					}
				}
				break;
			case 4:
				for (sint16 y = 0; y < newzoomheight; y++) {
					uint8* p1 = rezoom_baseimage[n % env_t::num_threads] + baseoff + ((y * g_simgraph16.zoom_den[zoom_factor] + 0 - y_rem) / g_simgraph16.zoom_num[zoom_factor]) * (basewidth * 4);
					uint8* p2 = rezoom_baseimage[n % env_t::num_threads] + baseoff + ((y * g_simgraph16.zoom_den[zoom_factor] + 1 - y_rem) / g_simgraph16.zoom_num[zoom_factor]) * (basewidth * 4);
					uint8* p3 = rezoom_baseimage[n % env_t::num_threads] + baseoff + ((y * g_simgraph16.zoom_den[zoom_factor] + 2 - y_rem) / g_simgraph16.zoom_num[zoom_factor]) * (basewidth * 4);
					uint8* p4 = rezoom_baseimage[n % env_t::num_threads] + baseoff + ((y * g_simgraph16.zoom_den[zoom_factor] + 3 - y_rem) / g_simgraph16.zoom_num[zoom_factor]) * (basewidth * 4);
					for (sint16 x = 0; x < newzoomwidth; x++) {
						uint8 valid = 0;
						uint16 r = 0, g = 0, b = 0;
						sint16 xreal1 = ((x * g_simgraph16.zoom_den[zoom_factor] + 0 - x_rem) / g_simgraph16.zoom_num[zoom_factor]) * 4;
						sint16 xreal2 = ((x * g_simgraph16.zoom_den[zoom_factor] + 1 - x_rem) / g_simgraph16.zoom_num[zoom_factor]) * 4;
						sint16 xreal3 = ((x * g_simgraph16.zoom_den[zoom_factor] + 2 - x_rem) / g_simgraph16.zoom_num[zoom_factor]) * 4;
						sint16 xreal4 = ((x * g_simgraph16.zoom_den[zoom_factor] + 3 - x_rem) / g_simgraph16.zoom_num[zoom_factor]) * 4;
						SumSubpixel(p1 + xreal1);
						SumSubpixel(p1 + xreal2);
						SumSubpixel(p1 + xreal3);
						SumSubpixel(p1 + xreal4);
						SumSubpixel(p2 + xreal1);
						SumSubpixel(p2 + xreal2);
						SumSubpixel(p2 + xreal3);
						SumSubpixel(p2 + xreal4);
						SumSubpixel(p3 + xreal1);
						SumSubpixel(p3 + xreal2);
						SumSubpixel(p3 + xreal3);
						SumSubpixel(p3 + xreal4);
						SumSubpixel(p4 + xreal1);
						SumSubpixel(p4 + xreal2);
						SumSubpixel(p4 + xreal3);
						SumSubpixel(p4 + xreal4);
						if (valid == 0) {
							*dest++ = 0x73FE;
						}
						else if (valid == 255) {
							*dest++ = (0x8000 | r) + (((uint16)g) << 5) + (((uint16)b) << 10);
						}
						else {
							*dest++ = (r / valid) | (((uint16)(g / valid)) << 5) | (((uint16)(b / valid)) << 10);
						}
					}
				}
				break;
			case 8:
				for (sint16 y = 0; y < newzoomheight; y++) {
					uint8* p1 = rezoom_baseimage[n % env_t::num_threads] + baseoff + ((y * g_simgraph16.zoom_den[zoom_factor] + 0 - y_rem) / g_simgraph16.zoom_num[zoom_factor]) * (basewidth * 4);
					uint8* p2 = rezoom_baseimage[n % env_t::num_threads] + baseoff + ((y * g_simgraph16.zoom_den[zoom_factor] + 1 - y_rem) / g_simgraph16.zoom_num[zoom_factor]) * (basewidth * 4);
					uint8* p3 = rezoom_baseimage[n % env_t::num_threads] + baseoff + ((y * g_simgraph16.zoom_den[zoom_factor] + 2 - y_rem) / g_simgraph16.zoom_num[zoom_factor]) * (basewidth * 4);
					uint8* p4 = rezoom_baseimage[n % env_t::num_threads] + baseoff + ((y * g_simgraph16.zoom_den[zoom_factor] + 3 - y_rem) / g_simgraph16.zoom_num[zoom_factor]) * (basewidth * 4);
					uint8* p5 = rezoom_baseimage[n % env_t::num_threads] + baseoff + ((y * g_simgraph16.zoom_den[zoom_factor] + 4 - y_rem) / g_simgraph16.zoom_num[zoom_factor]) * (basewidth * 4);
					uint8* p6 = rezoom_baseimage[n % env_t::num_threads] + baseoff + ((y * g_simgraph16.zoom_den[zoom_factor] + 5 - y_rem) / g_simgraph16.zoom_num[zoom_factor]) * (basewidth * 4);
					uint8* p7 = rezoom_baseimage[n % env_t::num_threads] + baseoff + ((y * g_simgraph16.zoom_den[zoom_factor] + 6 - y_rem) / g_simgraph16.zoom_num[zoom_factor]) * (basewidth * 4);
					uint8* p8 = rezoom_baseimage[n % env_t::num_threads] + baseoff + ((y * g_simgraph16.zoom_den[zoom_factor] + 7 - y_rem) / g_simgraph16.zoom_num[zoom_factor]) * (basewidth * 4);
					for (sint16 x = 0; x < newzoomwidth; x++) {
						uint8 valid = 0;
						uint16 r = 0, g = 0, b = 0;
						sint16 xreal1 = ((x * g_simgraph16.zoom_den[zoom_factor] + 0 - x_rem) / g_simgraph16.zoom_num[zoom_factor]) * 4;
						sint16 xreal2 = ((x * g_simgraph16.zoom_den[zoom_factor] + 1 - x_rem) / g_simgraph16.zoom_num[zoom_factor]) * 4;
						sint16 xreal3 = ((x * g_simgraph16.zoom_den[zoom_factor] + 2 - x_rem) / g_simgraph16.zoom_num[zoom_factor]) * 4;
						sint16 xreal4 = ((x * g_simgraph16.zoom_den[zoom_factor] + 3 - x_rem) / g_simgraph16.zoom_num[zoom_factor]) * 4;
						sint16 xreal5 = ((x * g_simgraph16.zoom_den[zoom_factor] + 4 - x_rem) / g_simgraph16.zoom_num[zoom_factor]) * 4;
						sint16 xreal6 = ((x * g_simgraph16.zoom_den[zoom_factor] + 5 - x_rem) / g_simgraph16.zoom_num[zoom_factor]) * 4;
						sint16 xreal7 = ((x * g_simgraph16.zoom_den[zoom_factor] + 6 - x_rem) / g_simgraph16.zoom_num[zoom_factor]) * 4;
						sint16 xreal8 = ((x * g_simgraph16.zoom_den[zoom_factor] + 7 - x_rem) / g_simgraph16.zoom_num[zoom_factor]) * 4;
						SumSubpixel(p1 + xreal1);
						SumSubpixel(p1 + xreal2);
						SumSubpixel(p1 + xreal3);
						SumSubpixel(p1 + xreal4);
						SumSubpixel(p1 + xreal5);
						SumSubpixel(p1 + xreal6);
						SumSubpixel(p1 + xreal7);
						SumSubpixel(p1 + xreal8);
						SumSubpixel(p2 + xreal1);
						SumSubpixel(p2 + xreal2);
						SumSubpixel(p2 + xreal3);
						SumSubpixel(p2 + xreal4);
						SumSubpixel(p2 + xreal5);
						SumSubpixel(p2 + xreal6);
						SumSubpixel(p2 + xreal7);
						SumSubpixel(p2 + xreal8);
						SumSubpixel(p3 + xreal1);
						SumSubpixel(p3 + xreal2);
						SumSubpixel(p3 + xreal3);
						SumSubpixel(p3 + xreal4);
						SumSubpixel(p3 + xreal5);
						SumSubpixel(p3 + xreal6);
						SumSubpixel(p3 + xreal7);
						SumSubpixel(p3 + xreal8);
						SumSubpixel(p4 + xreal1);
						SumSubpixel(p4 + xreal2);
						SumSubpixel(p4 + xreal3);
						SumSubpixel(p4 + xreal4);
						SumSubpixel(p4 + xreal5);
						SumSubpixel(p4 + xreal6);
						SumSubpixel(p4 + xreal7);
						SumSubpixel(p4 + xreal8);
						SumSubpixel(p5 + xreal1);
						SumSubpixel(p5 + xreal2);
						SumSubpixel(p5 + xreal3);
						SumSubpixel(p5 + xreal4);
						SumSubpixel(p5 + xreal5);
						SumSubpixel(p5 + xreal6);
						SumSubpixel(p5 + xreal7);
						SumSubpixel(p5 + xreal8);
						SumSubpixel(p6 + xreal1);
						SumSubpixel(p6 + xreal2);
						SumSubpixel(p6 + xreal3);
						SumSubpixel(p6 + xreal4);
						SumSubpixel(p6 + xreal5);
						SumSubpixel(p6 + xreal6);
						SumSubpixel(p6 + xreal7);
						SumSubpixel(p6 + xreal8);
						SumSubpixel(p7 + xreal1);
						SumSubpixel(p7 + xreal2);
						SumSubpixel(p7 + xreal3);
						SumSubpixel(p7 + xreal4);
						SumSubpixel(p7 + xreal5);
						SumSubpixel(p7 + xreal6);
						SumSubpixel(p7 + xreal7);
						SumSubpixel(p7 + xreal8);
						SumSubpixel(p8 + xreal1);
						SumSubpixel(p8 + xreal2);
						SumSubpixel(p8 + xreal3);
						SumSubpixel(p8 + xreal4);
						SumSubpixel(p8 + xreal5);
						SumSubpixel(p8 + xreal6);
						SumSubpixel(p8 + xreal7);
						SumSubpixel(p8 + xreal8);
						if (valid == 0) {
							*dest++ = 0x73FE;
						}
						else if (valid == 255) {
							*dest++ = (0x8000 | r) + (((uint16)g) << 5) + (((uint16)b) << 10);
						}
						else {
							*dest++ = (r / valid) | (((uint16)(g / valid)) << 5) | (((uint16)(b / valid)) << 10);
						}
					}
				}
				break;
			default: assert(0);
			}

			// now encode the image again
			dest = reinterpret_cast<PIXVAL*>(rezoom_baseimage[n % env_t::num_threads]);
			for (sint16 y = 0; y < newzoomheight; y++) {
				PIXVAL* line = ((PIXVAL*)rezoom_baseimage2[n % env_t::num_threads]) + (y * newzoomwidth);
				PIXVAL count;
				sint16 x = 0;
				uint16 clear_colored_run_pair_count = 0;

				do {
					// check length of transparent pixels
					for (count = 0; x < newzoomwidth && line[x] == 0x73FE; count++, x++)
					{
					}
					// first runlength: transparent pixels
					*dest++ = count;
					uint16 has_alpha = 0;
					// copy for non-transparent
					count = 0;
					while (x < newzoomwidth && line[x] != 0x73FE) {
						PIXVAL pixval = line[x++];
						if (pixval >= 0x8020 && !has_alpha) {
							if (count) {
								*dest++ = count;
								dest += count;
								count = 0;
								*dest++ = TRANSPARENT_RUN;
							}
							has_alpha = TRANSPARENT_RUN;
						}
						else if (pixval < 0x8020 && has_alpha) {
							if (count) {
								*dest++ = count + TRANSPARENT_RUN;
								dest += count;
								count = 0;
								*dest++ = TRANSPARENT_RUN;
							}
							has_alpha = 0;
						}
						count++;
						dest[count] = pixval;
					}

					/*
					 * If it is not the first clear-colored-run pair and its colored run is empty
					 * --> it is superfluous and can be removed by rolling back the pointer
					 */
					if (clear_colored_run_pair_count > 0 && count == 0) {
						dest--;
						// this only happens at the end of a line, so no need to increment clear_colored_run_pair_count
					}
					else {
						*dest++ = count + has_alpha; // number of colored pixels
						dest += count; // skip them
						clear_colored_run_pair_count++;
					}
				} while (x < newzoomwidth);
				*dest++ = 0; // mark line end
			}

			// something left?
			img.img.w = newzoomwidth;
			img.img.h = newzoomheight;
			if (newzoomheight > 0) {
				const size_t zoom_len = (size_t)(((uint8*)dest) - ((uint8*)rezoom_baseimage[n % env_t::num_threads]));
				img.zoom_len = (uint32)(zoom_len / sizeof(PIXVAL));
				img.zoom_data = MALLOCN(PIXVAL, img.zoom_len);
				assert(img.zoom_data);
				memcpy(img.zoom_data, rezoom_baseimage[n % env_t::num_threads], zoom_len);
			}
		}
		else {
			//			if (img.img.w <= 0) {
			//				// h=0 will be ignored, with w=0 there was an error!
			//				printf("WARNING: image%d w=0!\n", n);
			//			}
			img.img.h = 0;
		}
		img.recode_flags &= ~FLAG_REZOOM;
#ifdef MULTI_THREAD
		pthread_mutex_unlock(&rezoom_img_mutex[n % env_t::num_threads]);
#endif
	}
}


/**
 * Flag all images to recode colors on next draw
 */
void imagemanager_t::recode()
{
	for (image_id n = 0; n < images.get_count(); n++) {
		images[n].player_flags = 0xFFFF;  // recode all player colors
		images[n].base_player_flags = 0xFFFF;  // recode all player colors
	}
}


/**
 * Flag all images for rezoom on next draw
 */
void imagemanager_t::rezoom()
{
	for (image_id n = 0; n < images.get_count(); n++) {
		if ((images[n].recode_flags & FLAG_ZOOMABLE) != 0 && images[n].base.h > 0) {
			images[n].recode_flags |= FLAG_REZOOM;
		}
	}
}


// query actual size
scr_rect imagemanager_t::get_image_offset(image_id image)
{
	if (img_t* img = get_image_size(image)) {
		return scr_rect{
			img->x,
			img->y,
			img->w,
			img->h
		};
	}
	return scr_rect{ 0, 0, 0, 0 };
}


// query un-zoomed size
scr_rect imagemanager_t::get_base_image_offset(image_id image)
{
	if (img_t* img = get_base_image_size(image)) {
		return scr_rect{
			img->x,
			img->y,
			img->w,
			img->h
		};
	}
	return scr_rect{ 0, 0, 0, 0 };
}


// force a certain size on a image (for rescaling tool images)
// base.data points to zoom_data!
scr_coord_val imagemanager_t::fit_img_to_width(const image_id n, sint16 new_w)
{
	if (n < images.get_count()) {
		imd& image = images[n];
		if (image.base.h > 0 && image.img.w != new_w) {
			for (int i = 0; i <= MAX_ZOOM_FACTOR; i++) {
				int zoom_w = (image.base.w * g_simgraph16.zoom_num[i]) / g_simgraph16.zoom_den[i];
				if (zoom_w <= new_w) {
					uint8 old_zoom_flag = image.recode_flags & FLAG_ZOOMABLE;
					image.recode_flags |= FLAG_REZOOM | FLAG_ZOOMABLE;
					rezoom_img(n, i);
					if (image.recode_flags & FLAG_HAS_PLAYER_COLOR) {
						if (image.base_player_data) {
							for (uint8 i = 0; i < MAX_PLAYER_COUNT; i++) {
								if (image.base_player_data[i] != NULL) {
									free(image.base_player_data[i]);
									image.base_player_data[i] = NULL;
								}
							}
						}
					}
					else {
						free(image.base_recoded_data);
						image.base_recoded_data = NULL;
					}
					image.base_player_flags = 0xFFFF;
					image.recode_flags &= ~FLAG_ZOOMABLE;
					image.recode_flags |= old_zoom_flag;
					return image.img.w;
				}
			}
		}
	}
}


// get next smallest size when scaling to percent
scr_size imagemanager_t::get_best_matching_size(const image_id n, sint16 zoom_percent)
{
	if (n < images.get_count()) {
		imd& image = images[n];
		int new_w = (image.base.w * zoom_percent + 1) / 100;
		for (int i = 0; i <= MAX_ZOOM_FACTOR; i++) {
			int zoom_w = (image.base.w * g_simgraph16.zoom_num[i]) / g_simgraph16.zoom_den[i];
			int zoom_h = (image.base.h * g_simgraph16.zoom_num[i]) / g_simgraph16.zoom_den[i];
			if (zoom_w <= new_w) {
				// first size smaller or equal to requested
				return scr_size(zoom_w, zoom_h);
			}
		}
	}
	return scr_size(32, 32); // default size
}



void imagemanager_t::init()
{
	if (image_manager_ready) return;
#ifdef MULTI_THREAD
	pthread_mutex_init(&recode_img_mutex, NULL);
#endif
	for (int i = 0; i < MAX_THREADS; ++i) {
#ifdef MULTI_THREAD
		pthread_mutex_init(&rezoom_img_mutex[i], NULL);
#endif
		rezoom_baseimage[i] = NULL;
		rezoom_baseimage2[i] = NULL;
		rezoom_size[i] = 0;
	}
	image_manager_ready = true;

	// Calculate daylight rgbmap and save it for unshaded tile drawing
	// init player colors
	for (int i = 0; i < MAX_PLAYER_COUNT; i++) {
		player_offsets[i][0] = i * 8;
		player_offsets[i][1] = i * 8 + 24;
	}
	player_day = 0;

	calc_base_pal_from_night_shift(0);

	memcpy(specialcolormap_all_day, specialcolormap_day_night, 256 * sizeof(PIXVAL));
	memcpy(rgbmap_all_day, rgbmap_day_night, RGBMAPSIZE * sizeof(PIXVAL));

}


void imagemanager_t::exit()
{
	if (!image_manager_ready) return;
	free_all_images_above(0);
	for (int i = 0; i < MAX_THREADS; ++i) {
		free(rezoom_baseimage[i]);
		free(rezoom_baseimage2[i]);
#ifdef MULTI_THREAD
		pthread_mutex_destroy(&rezoom_img_mutex[i]);
#endif
	}
#ifdef MULTI_THREAD
	pthread_mutex_destroy(&recode_img_mutex);
#endif
	image_manager_ready = false;
}


bool imagemanager_t::is_ready()
{
	return image_manager_ready;
}


img_t* imagemanager_t::get_image_size(image_id id)
{
	if (id < images.get_count()) {
		if (images[id].recode_flags & FLAG_REZOOM) {
			rezoom_img(id, gfx->get_zoom_factor());
		}
		return reinterpret_cast<img_t*>(&(images[id].img));
	}
	return NULL;
}


// base image (can be xoomed in case of unrezoomable images!)
// 
img_t* imagemanager_t::get_base_image_size(image_id id)
{
	if (id < images.get_count()) {
		imd& image = images[id];
		if (image.recode_flags&FLAG_ZOOMABLE  ||  image.zoom_data==NULL) {
			image.base.data = image.base_data;
			return &(image.base);
		}
		else {
			// unzoomable images could be ironically zoomed once to fit the size
			image.img.data = image.zoom_data;
			return &(images[id].img);
		}
	}
	return NULL;
}


// with all player colors etc flattened.
img_t* imagemanager_t::get_base_image(image_id id, uint8 player_nr)
{
	if (id < images.get_count()) {
		imd& image = images[id];
		player_nr *= image.base_player_flags & FLAG_HAS_PLAYER_COLOR;
		if (image.base_player_flags & (1 << player_nr)) {
			recode_base_img(id, player_nr);
		}
		// zoomed or not?
		img_t& im = (image.recode_flags & FLAG_ZOOMABLE || image.zoom_data == NULL) ? image.base : image.img;
		im.data = (image.recode_flags & FLAG_HAS_PLAYER_COLOR) ? image.base_player_data[player_nr] : image.base_recoded_data;
		return &im;
	}
	return NULL;
}


img_t* imagemanager_t::get_image(image_id id, uint8 player_nr, bool daynight)
{
   if (id < images.get_count()) {
		// need to go to nightmode and or rezoomed?
	   imd& im = images[id];
	   if (im.recode_flags & FLAG_HAS_PLAYER_COLOR) {
		   if ((im.recode_flags & FLAG_REZOOM)) {
			   rezoom_img(id, gfx->get_zoom_factor());
			   recode_img(id, player_nr, daynight);
		   }
		   else if (im.player_flags & (1 << player_nr)) {
			   recode_img(id, player_nr, daynight);
		   }
		   im.img.data = im.player_data[player_nr];
		   return &(im.img);
	   }
	   else {
		   if ((im.recode_flags & FLAG_REZOOM)) {
			   rezoom_img(id, gfx->get_zoom_factor());
			   recode_img(id, 0, daynight);
		   }
		   else if (im.player_flags & 1) {
			   recode_img(id, 0, daynight);
		   }
		   im.img.data = im.recoded_data;
		   return &(im.img);
	   }
	}
	return NULL;
}


uint32 imagemanager_t::get_count()
{
	return images.get_count();
}


image_id imagemanager_t::register_image(const image_t* image_in)
{
	/* valid image? */
	if (image_in->len == 0 || image_in->h == 0) {
		dbg->warning("register_image()", "Ignoring image because of missing data");
		return IMG_EMPTY;
	}

	if (images.get_count() == images.get_capacity()) {
		images.reserve(images.get_count() + 1024);
	}

	const image_id id = images.get_count();
	struct imd image;

	image.img.x = image_in->x;
	image.img.w = image_in->w;
	image.img.y = image_in->y;
	image.img.h = image_in->h;
	image.img.data = NULL;
	image.base = image.img;

	image.recode_flags = FLAG_REZOOM;
	if (image_in->zoomable) {
		image.recode_flags |= FLAG_ZOOMABLE;
	}

	// find out if there are really player colors
	for (PIXVAL* src = image_in->data, y = 0; y < image_in->h; ++y) {
		uint16 runlen;

		// decode line
		runlen = *src++;
		do {
			// clear run .. nothing to do
			runlen = *src++;
			if (runlen & TRANSPARENT_RUN) {
				image.recode_flags |= FLAG_HAS_TRANSPARENT_COLOR;
				runlen &= ~TRANSPARENT_RUN;
			}
			// no this many color pixel
			while (runlen--) {
				// get rgb components
				PIXVAL s = *src++;
				if (s >= 0x8000 && s < 0x8010) {
					image.recode_flags |= FLAG_HAS_PLAYER_COLOR;
				}
				else if (s >= 0x8020 && (s - 0x8020 < 16 * 31)) {
					// Transparent player color
					image.recode_flags |= FLAG_HAS_PLAYER_COLOR;
				}
			}
			runlen = *src++;
		} while (runlen != 0); // end of row: runlen == 0
	}

	image.player_data = NULL;
	image.player_flags = 0xFFFF; // recode all player colors

	image.base_player_data = NULL;
	image.base_player_flags = 0xFFFF; // recode all player colors

	image.zoom_data = NULL;
	image.zoom_len = 0;

	// since we do not recode them, we can work with the original data
	image.base_data = image_in->data;
	image.base_len = image_in->len;

	images.append(image);

	return id;
}


// delete all images above a certain number ...
// (mostly needed when changing climate zones)
void imagemanager_t::free_all_images_above(image_id above)
{
  for (image_id id = images.get_count(); id > above; ) {
		--id;
		if (images[id].zoom_data != NULL) {
		free(images[id].zoom_data);
		}
		if (images[id].player_data) {
			if (images[id].recode_flags & FLAG_HAS_PLAYER_COLOR) {
				for (uint8 i = 0; i < MAX_PLAYER_COUNT; i++) {
					if (images[id].player_data[i] != NULL) {
						free(images[id].player_data[i]);
					}
				}
			}
			free(images[id].player_data);
		}
		if (images[id].base_player_data) {
			if (images[id].recode_flags & FLAG_HAS_PLAYER_COLOR) {
				for (uint8 i = 0; i < MAX_PLAYER_COUNT; i++) {
					if (images[id].base_player_data[i] != NULL) {
						free(images[id].base_player_data[i]);
					}
				}
			}
			free(images[id].base_player_data);
		}
		images.remove_at(id);
	}
}


