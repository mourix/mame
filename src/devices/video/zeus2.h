// license:BSD-3-Clause
// copyright-holders:Aaron Giles
/*************************************************************************

    Midway Zeus2 Video

**************************************************************************/
#ifndef MAME_VIDEO_ZEUS2_H
#define MAME_VIDEO_ZEUS2_H

#pragma once

#include "cpu/tms320c3x/tms320c3x.h"
#include "video/poly.h"

#include "video/rgbutil.h"

#include "endianness.h"

#include <array>
#include <bit>
#include <cassert>
#include <memory>
#include <vector>


/*************************************
*  Constants
*************************************/
#define ZEUS2_VIDEO_CLOCK     XTAL(66'666'700)

#define DUMP_WAVE_RAM       0
#define PRINT_TEX_INFO      0

/*************************************
*  Type definitions
*************************************/

class zeus2_device;

// where a row crosses the outline, and the values there; z is eye z in 12.16, l the light
struct zeus2_crossing
{
	float           x, u, v, z, l;
};

struct zeus2_edge
{
	float           ytop, ybot;
	zeus2_crossing  top, bottom;
	zeus2_crossing  step;           // change per scanline
};

struct zeus2_poly_extra_data
{
	const uint32_t *palbase;
	const uint32_t *texbase;
	uint16_t        solidcolor;
	uint16_t        transcolor;
	uint16_t        texwidth;
	uint32_t        srcAlpha;
	uint32_t        dstAlpha;
	bool            object_color_enable;
	bool            object_color_add;
	rgb_t           object_color;
	// Render window latched here because rendering is deferred and mwskins moves it mid-frame
	uint32_t        frame_base;
	uint32_t        frame_shift;
	bool            texture_alpha;
	bool            texture_rgb555;
	bool            solid_color_enable;
	bool            solid_enable;
	bool            blend_enable;
	int32_t         depth_bias;         // 12.16
	bool            depth_test_enable;
	bool            depth_write_enable;
	bool            depth_at_center;
	bool            point_sample;
	bool            key_shade;

	// non-horizontal edges of the projected outline
	int             numedges;
	zeus2_edge      edge[4];
};

/*************************************
*  Polygon renderer
*************************************/
class zeus2_renderer : public poly_manager<float, zeus2_poly_extra_data, 4>
{
public:
	zeus2_renderer(zeus2_device *state);

	template <uint8_t (*GetTexel)(zeus2_device &, const uint32_t *, int, int, int)>
	void render_poly_8bit(int32_t scanline, const extent_t& extent, const zeus2_poly_extra_data& object, int threadid);

	void zeus2_draw_quad(const uint32_t *databuffer, uint32_t texdata, int logit);
	void zeus2_draw_mesh_vertex(const uint32_t *databuffer, uint32_t texdata, uint8_t cmd, int logit);
	void zeus2_draw_direct_quad(const uint32_t *databuffer, int logit);
	void update_palette();

private:
	float zeus2_light_intensity(float nx, float ny, float nz);
	float zeus2_light_unity() const;
	float zeus2_vertex_scale() const;
	float zeus2_uv_scale() const;
	void zeus2_transform_vertex(vertex_t &vert, float fScale, uint32_t texdata, int logit);
	void zeus2_render_poly(vertex_t *vert, int numverts, uint32_t texdata, int logit);

	zeus2_device *m_state;
	vertex_t m_meshvert[3];   // pm3dli microcode vertex slots D, E and F
	poly_array<std::array<uint32_t, 256>, 1> m_palettes;   // queued polygons keep the palette they were drawn with
	std::vector<extent_t> m_extents;
};

/*************************************
*  Zeus2 Video Device
*************************************/
class zeus2_device : public device_t, public device_video_interface
{
public:
	zeus2_device(const machine_config &mconfig, const char *tag, device_t *owner, uint32_t clock);

	uint32_t screen_update(screen_device &screen, bitmap_rgb32 &bitmap, const rectangle &cliprect);
	uint32_t zeus2_r(offs_t offset);
	void zeus2_w(offs_t offset, uint32_t data);
	TIMER_CALLBACK_MEMBER(vsync_stop);
	TIMER_CALLBACK_MEMBER(vsync_start);

	auto vsync_callback() { return m_vsync.bind(); }
	auto irq_callback() { return m_irq.bind(); }

	devcb_write_line   m_vsync;
	devcb_write_line   m_irq;

	void set_float_mode(int mode) { m_atlantis = mode; }
	int m_atlantis; // Used to switch to using IEEE754 floating point format for atlantis

	uint32_t m_zeusbase[0x80];
	uint32_t m_renderRegs[0x50];

	std::unique_ptr<zeus2_renderer> poly;

	rectangle zeus_cliprect;

	int m_palSize;
	float zeus_matrix[3][3];
	float zeus_trans[4];
	float zeus_light[3];   // the light vector, or a fade or depth offset in the routines that have no light vector
	uint32_t zeus_texbase;
	int zeus_quad_size;

	static constexpr int DEPTH_EXTRA_BITS = 4;   // fraction bits of a stored depth beyond the 12.12 of a host word

	std::unique_ptr<uint32_t[]> m_waveram;
	std::unique_ptr<uint32_t[]> m_frameColor;
	std::unique_ptr<int32_t[]> m_frameDepth;   // 12.16, the low four bits at the top of the host word; guess
	uint32_t m_pal_table[0x100];
	float m_interpFactor;
	uint32_t m_lightTable[0x80];
	uint32_t m_lightTableBase;
	uint32_t m_lightTableSize;
	uint32_t m_curUCodeSrc;
	// how the loaded microcode routine differs from the common one
	struct ucode_traits
	{
		bool depth_offset = false;   // thegrid adds the third word of the light vector to the depth
		bool limit_y = false;
		bool exact_slopes = false;   // edge slopes take y before it is rounded
		bool fade_light_by_z = false;
		bool scale_light = false;   // baked light is scaled by the cross-fade level
		bool far_depth = false;   // the depth is a constant 4095.9375
	};
	ucode_traits m_ucodeTraits;
	uint32_t m_curPalTableSrc;
	uint32_t m_texmodeReg;

	emu_timer *int_timer;
	emu_timer *vsync_start_timer;
	emu_timer *vsync_stop_timer;

	enum system_t { THEGRID, CRUSNEXO, MWSKINS };
	void set_system_type(system_t type) { m_system = type; }
	system_t m_system;
#if PRINT_TEX_INFO
	void check_tex(uint32_t &texmode, float &zObj, float &zMat, float &zOff);
	std::string tex_info(void);
#endif

	uint32_t *WAVERAM_BLOCK0(unsigned blocknum) { return m_waveram.get() + (8 / sizeof(uint32_t)) * (blocknum); }

protected:
	// device_t implementation
	virtual void device_start() override ATTR_COLD;
	virtual void device_reset() override ATTR_COLD;
	virtual void device_stop() override ATTR_COLD;
	virtual void device_post_load() override ATTR_COLD;

private:
	static constexpr unsigned WAVERAM0_WIDTH    = 1024;
	static constexpr unsigned WAVERAM0_HEIGHT   = 2048;

	static constexpr unsigned WAVERAM1_WIDTH    = 512;
	static constexpr unsigned WAVERAM1_HEIGHT   = 1024;

	// Texel addressing wraps within waveram: crusnexo puts textures near the end of the buffer
	// and addresses rows past it, so a fetch that runs off the end must continue from the start.
	template <typename T, typename U>
	auto WAVERAM_WRAP(U *base, offs_t offset)
	{
		static_assert(std::has_single_bit(sizeof(T)));
		static_assert(sizeof(T) <= sizeof(U));
		constexpr unsigned shift = std::countr_zero(sizeof(T));
		constexpr unsigned scale = std::countr_zero(sizeof(U)) - shift;
		constexpr offs_t mask = (WAVERAM0_WIDTH * WAVERAM0_HEIGHT * 8 - 1) >> shift;
		const offs_t wrapped = (((base - m_waveram.get()) << scale) + offset) & mask;
		if constexpr (sizeof(T) == sizeof(U))
			return reinterpret_cast<T *>(&m_waveram[wrapped]);
		else
			return util::little_endian_cast<T>(m_waveram.get()) + wrapped;
	}

	uint8_t WAVERAM_READ8(const uint32_t *base, offs_t bytenum) { return *WAVERAM_WRAP<uint8_t>(base, bytenum); }
	void WAVERAM_WRITE8(uint32_t *base, offs_t bytenum, uint8_t data) { *WAVERAM_WRAP<uint8_t>(base, bytenum) = data; }

	uint16_t WAVERAM_READ16(const uint32_t *base, offs_t wordnum) { return *WAVERAM_WRAP<uint16_t>(base, wordnum); }
	void WAVERAM_WRITE16(uint32_t *base, offs_t wordnum, uint16_t data) { *WAVERAM_WRAP<uint16_t>(base, wordnum) = data; }

	uint32_t WAVERAM_READ32(const uint32_t *base, offs_t dwordnum) { return *WAVERAM_WRAP<uint32_t>(base, dwordnum); }
	void WAVERAM_WRITE32(uint32_t *base, offs_t dwordnum, uint32_t data) { *WAVERAM_WRAP<uint32_t>(base, dwordnum) = data; }

	TIMER_CALLBACK_MEMBER(int_timer_callback);
	attotime time_until_line(uint32_t line, const attotime &fallback) const;
	void rearm_vsync();
	void zeus2_register32_w(offs_t offset, uint32_t data, int logit);
	void zeus2_register_update(offs_t offset, uint32_t oldval, int logit);
	bool zeus2_fifo_process(const uint32_t *data, int numwords);
	void zeus2_pointer_write(uint8_t which, uint32_t value, int logit);
	void load_pal_table(const uint32_t *wavePtr, uint32_t ctrl, int logit);
	void update_ucode_traits();
	void load_light_table(const uint32_t *wavePtr, uint32_t ctrl, int logit);
	void zeus2_draw_model(uint32_t baseaddr, uint16_t count, int logit);
	void log_fifo_command(const uint32_t *data, int numwords, const char *suffix);

	/*************************************
	*  Member variables
	*************************************/
	uint8_t log_fifo;

	uint32_t zeus_fifo[20];
	uint8_t zeus_fifo_words;

	uint32_t m_fill_color;
	int32_t m_fill_depth;

	int m_yScale;

#if PRINT_TEX_INFO
	std::map<uint32_t, std::string> tex_map;
#endif

public:
	/*************************************
	*  Inlines for block addressing
	*************************************/
	float convert_float(uint32_t val)
	{
		if (m_atlantis)
			return reinterpret_cast<float&>(val);
		else
			return tms320c3x_device::fp_to_float(val);
	}

	uint32_t frame_row_shift() const { return 9 + m_yScale; }

	uint32_t frame_addr_from_xy(uint32_t x, uint32_t y, bool render)
	{
		uint32_t addr;
		if (render) {
			// Rend XOffset/YOffset place the render window in the frame buffer
			addr = (m_renderRegs[0x4] << frame_row_shift()) + m_renderRegs[0x3];
		}
		else {
			// y.16:x.16 row/col
			// Ignore col for now
			addr = m_zeusbase[0x38] >> (16 - 9 - 2 * m_yScale);
		}
		addr += (y << frame_row_shift()) + x;
		return addr;
	}

	// Convert Physical 0xRRRRCCCC to frame buffer address
	// Based on address reg 51 (no scaling)
	uint32_t frame_addr_from_phys_addr(uint32_t physAddr)
	{
		uint32_t addr = (((physAddr & 0x3ff0000) >> (16 - 9)) | (physAddr & 0x1ff)) << 1;
		return addr;
	}

	// Read from frame buffer
	void frame_read()
	{
		poly->wait("FRAME_READ");
		uint32_t addr = frame_addr_from_phys_addr(m_zeusbase[0x51]);
		m_zeusbase[0x58] = m_frameColor[addr];
		m_zeusbase[0x59] = m_frameColor[addr + 1];
		m_zeusbase[0x5a] = std::rotr(uint32_t(m_frameDepth[addr]), DEPTH_EXTRA_BITS);
		if (m_zeusbase[0x5e] & 0x40)
		{
			m_zeusbase[0x51]++;
			m_zeusbase[0x51] += (m_zeusbase[0x51] & 0x200) << 7;
			m_zeusbase[0x51] &= ~0xfe00;
		}
	}

	// Write to frame buffer
	void frame_write()
	{
		poly->wait("FRAME_WRITE");
		uint32_t addr = frame_addr_from_phys_addr(m_zeusbase[0x51]);
		if (m_zeusbase[0x57] & 0x1)
			m_frameColor[addr] = m_zeusbase[0x58];
		if (m_zeusbase[0x5e] & 0x20) {
			if (m_zeusbase[0x57] & 0x4)
				m_frameColor[addr + 1] = m_zeusbase[0x5a];
		} else
		{
			if (m_zeusbase[0x57] & 0x4)
				m_frameColor[addr + 1] = m_zeusbase[0x59];
			if (m_zeusbase[0x57] & 0x10)
				m_frameDepth[addr] = std::rotl(m_zeusbase[0x5a], DEPTH_EXTRA_BITS);
		}

		if (m_zeusbase[0x5e] & 0x40)
		{
			m_zeusbase[0x51]++;
			m_zeusbase[0x51] += (m_zeusbase[0x51] & 0x200) << 7;
			m_zeusbase[0x51] &= ~0xfe00;
		}
	}

	uint32_t *waveram0_ptr_from_expanded_addr(uint32_t addr)
	{
		uint32_t blocknum = (addr % WAVERAM0_WIDTH) + ((addr >> 16) % WAVERAM0_HEIGHT) * WAVERAM0_WIDTH;
		return WAVERAM_BLOCK0(blocknum);
	}

	/*************************************
	*  Inlines for rendering
	*************************************/
	static constexpr uint32_t conv_rgb555_to_rgb32(uint16_t color)
	{
		return ((color & 0x7c00) << 9) | ((color & 0x3e0) << 6) | ((color & 0x1f) << 3);
	}

	/*************************************
	*  texel accessors
	*************************************/
	// y can be negative, so it is divided with >>, which rounds down

	// 4x2 block size
	static uint8_t get_texel_8bit_4x2(zeus2_device &state, const uint32_t *base, int y, int x, int width)
	{
		uint32_t byteoffs = (y >> 1) * (width * 2) + ((x / 4) << 3) + ((y & 1) << 2) + (x & 3);
		return state.WAVERAM_READ8(base, byteoffs);
	}

	// 2x2 block size within 32 bits, 2 2x2 blocks stacked in y in 64 bits
	static uint8_t get_texel_4bit_2x2(zeus2_device &state, const uint32_t *base, int y, int x, int width)
	{
		uint32_t byteoffs = (y >> 2) * (width * 4) + ((x / 4) << 3) + ((y & 3) << 1) + ((x / 2) & 1);
		return (state.WAVERAM_READ8(base, byteoffs) >> (4 * (x & 1))) & 0x0f;
	}

	static uint8_t get_texel_8bit_2x2(zeus2_device &state, const uint32_t *base, int y, int x, int width)
	{
		uint32_t byteoffs = (y >> 2) * (width * 4) + ((x / 2) << 3) + ((y & 3) << 1) + (x & 1);
		return state.WAVERAM_READ8(base, byteoffs);
	}
	// 2x2 block size of texel, alpha in 64 bits
	// 8 Bit texel, 8 bit alpha
	static uint8_t get_texel_8bit_2x2_alpha(zeus2_device &state, const uint32_t *base, int y, int x, int width)
	{
		uint32_t byteoffs = (y >> 1) * (width * 2) + ((x / 2) << 2) + ((y & 1) << 1) + (x & 1);
		// Only grab RGB value for now
		byteoffs <<= 1;
		return state.WAVERAM_READ8(base, byteoffs + 0);
	}
	static uint8_t get_alpha_8bit_2x2_alpha(zeus2_device &state, const uint32_t *base, int y, int x, int width)
	{
		uint32_t byteoffs = (y >> 1) * (width * 2) + ((x / 2) << 2) + ((y & 1) << 1) + (x & 1);
		// Only grab Alpha value for now
		byteoffs <<= 1;
		return state.WAVERAM_READ8(base, byteoffs + 1);
	}
	// 2x2 block size of r5g5r5 in 64 bits
	static uint32_t get_rgb555(zeus2_device &state, const uint32_t *base, int y, int x, int width)
	{
		uint32_t wordoffs = (y >> 1) * (width * 2) + ((x / 2) << 2) + ((y & 1) << 1) + (x & 1);
		uint16_t color = state.WAVERAM_READ16(base, wordoffs);
		return ((color & 0x7c00) << 9) | ((color & 0x3e0) << 6) | ((color & 0x1f) << 3);
	}

};

// device type declaration
DECLARE_DEVICE_TYPE(ZEUS2, zeus2_device)

#endif // MAME_VIDEO_ZEUS2
