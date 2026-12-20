#include "../tpl/vector_tpl.h"
#include "imagemanager16.h"
#include "../dataobj/environment.h"
#include "../simdebug.h"
#include "../simtypes.h"
#include "simgraph.h"
#include "simgraph16.h"

#define TRANSPARENT_RUN (0x8000u)

#ifdef MULTI_THREAD
// currently just redrawing/rezooming
static pthread_mutex_t rezoom_img_mutex[MAX_THREADS];
static pthread_mutex_t recode_img_mutex;
#include "../utils/simthread.h"
#endif

void activate_player_color(sint8 player_nr, bool daynight);
extern PIXVAL rgbmap_day_night[];
PIXVAL pixval_to_rgb343(PIXVAL c);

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


/**
 * Convert a certain image data to actual output data
 */
static void recode_img_src_target(scr_coord_val h, PIXVAL* src, PIXVAL* target)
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
						if (*src < 0x8020 + (31 * 16)) {
							// expand transparent player color
							const uint8 alpha = (*src - 0x8020) % 31;
							const PIXVAL colour = rgbmap_day_night[(*src - 0x8020) / 31 + 0x8000];

							*target++ = 0x8020 + 31 * 31 + pixval_to_rgb343(colour) * 31 + alpha;
							src++;
						}
						else {
                         *target++ = *src++;
						}
					}
				}
				else {
					// now just convert the color pixels
					while (runlen--) {
						*target++ = rgbmap_day_night[*src++];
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
static void recode_img(const image_id n, const sint8 player_nr)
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
	activate_player_color(player_nr, true);
	recode_img_src_target(im.img.h, src, dest);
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
	if ((im.player_flags & (1 << player_nr)) == 0) {
		// other thread did already the re-code...
		pthread_mutex_unlock(&recode_img_mutex);
		return;
	}
#endif
	if (im.recode_flags & FLAG_HAS_PLAYER_COLOR && im.base_player_data == NULL) {
		im.player_data = (PIXVAL**)MALLOCN(PIXVAL*, MAX_PLAYER_COUNT);
		memset(im.player_data, 0, sizeof(PIXVAL*) * MAX_PLAYER_COUNT);
	}
	bool use_zoomed = im.zoom_data && !(im.recode_flags & FLAG_ZOOMABLE);	// zoomed as base!
	PIXVAL* src = use_zoomed ? im.zoom_data : im.base_data;
	PIXVAL*& dest = (im.recode_flags & FLAG_HAS_PLAYER_COLOR) ? im.player_data[player_nr] : im.recoded_data;
	if (dest == NULL) {
		dest = MALLOCN(PIXVAL, use_zoomed ? im.zoom_len : im.base_len);
	}
	// contains now the player color for day ...
	activate_player_color(player_nr, false);
	recode_img_src_target(im.img.h, src, dest);
	im.player_flags &= ~(1 << player_nr);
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


// force a certain size on a image (for rescaling tool images)
// base.data points to zoom_data!
void imagemanager_t::fit_img_to_width(const image_id n, sint16 new_w)
{
	if (n < images.get_count()) {
		imd &image = images[n];
		if (image.base.h > 0 && image.img.w != new_w) {
			for (int i = 0; i <= MAX_ZOOM_FACTOR; i++) {
				int zoom_w = (image.base.w * g_simgraph16.zoom_num[i]) / g_simgraph16.zoom_den[i];
				if (zoom_w <= new_w) {
					uint8 old_zoom_flag = image.recode_flags & FLAG_ZOOMABLE;
					image.recode_flags |= FLAG_REZOOM | FLAG_ZOOMABLE;
					rezoom_img(n, i);
					image.recode_flags &= ~FLAG_ZOOMABLE;
					image.recode_flags |= old_zoom_flag;
					return;
				}
			}
		}
	}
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
			recode_img(id, 0);
		}
		return reinterpret_cast<img_t*>(&(images[id].img));
	}
	return NULL;
}


// base image (can be xoomed in case of unrezoomable images!)
// 
img_t* imagemanager_t::get_base_image(image_id id)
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


img_t* imagemanager_t::get_image(image_id id, uint8 player_nr)
{
   if (id < images.get_count()) {
		// need to go to nightmode and or rezoomed?
	   imd& im = images[id];
	   if (im.recode_flags & FLAG_HAS_PLAYER_COLOR) {
		   if ((im.recode_flags & FLAG_REZOOM)) {
			   rezoom_img(id, gfx->get_zoom_factor());
			   recode_img(id, player_nr);
		   }
		   else if (im.player_flags & (1 << player_nr)) {
			   recode_img(id, player_nr);
		   }
		   im.img.data = im.player_data[player_nr];
		   return &(im.img);
	   }
	   else {
		   if ((im.recode_flags & FLAG_REZOOM)) {
			   rezoom_img(id, gfx->get_zoom_factor());
			   recode_img(id, 0);
		   }
		   else if (im.player_flags & 1) {
			   recode_img(id, 0);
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
	image.player_flags = 0xFFFF; // recode all player colors
	image.zoom_factor = ZOOM_NEUTRAL;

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
	image.base_player_data = NULL;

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


