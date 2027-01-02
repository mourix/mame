// license:BSD-3-Clause
// copyright-holders:Aaron Giles
/*************************************************************************

    Midway Zeus2 Video

**************************************************************************/
#include "emu.h"
#include "zeus2.h"

#include "input.h" // for video debug keys
#include "screen.h"

#include <algorithm>
#include <cmath>
#include <limits>


#define LOG_REGS         1
// Setting ALWAYS_LOG_FIFO will always log the fifo versus having to hold 'L'
#define ALWAYS_LOG_FIFO  0
// Log each vertex as it is unpacked and again once projected
#define LOG_VERTEX       0

/*************************************
*  Constructor
*************************************/
zeus2_renderer::zeus2_renderer(zeus2_device *state)
	: poly_manager<float, zeus2_poly_extra_data, 4>(state->machine())
	, m_state(state)
	, m_meshvert{}
{
	register_poly_array(m_palettes);
	update_palette();
}

void zeus2_renderer::update_palette()
{
	std::copy(std::begin(m_state->m_pal_table), std::end(m_state->m_pal_table), m_palettes.next().begin());
}

DEFINE_DEVICE_TYPE(ZEUS2, zeus2_device, "zeus2", "Midway Zeus2")

zeus2_device::zeus2_device(const machine_config &mconfig, const char *tag, device_t *owner, uint32_t clock)
	: device_t(mconfig, ZEUS2, tag, owner, clock)
	, device_video_interface(mconfig, *this)
	, m_vsync(*this), m_irq(*this), m_atlantis(0)
	, m_pal_table{}
{
}

/*************************************
*  Vertical sync generation
*************************************/

// VSync Start is reg 0x35's high half and VSync End reg 0x36's low half, in unscaled lines.
// The fallback covers the frames before the game programs the CRTC, when both read zero.
attotime zeus2_device::time_until_line(uint32_t line, const attotime &fallback) const
{
	line <<= m_yScale;
	if (line > screen().visible_area().bottom() && line < screen().height())
		return screen().time_until_pos(line);
	return fallback;
}

void zeus2_device::rearm_vsync()
{
	m_vsync(CLEAR_LINE);
	vsync_stop_timer->adjust(attotime::never);
	vsync_start_timer->adjust(time_until_line(m_zeusbase[0x35] >> 16, screen().time_until_vblank_start()));
}

TIMER_CALLBACK_MEMBER(zeus2_device::vsync_stop)
{
	rearm_vsync();
}

TIMER_CALLBACK_MEMBER(zeus2_device::vsync_start)
{
	m_vsync(ASSERT_LINE);
	vsync_stop_timer->adjust(time_until_line(m_zeusbase[0x36] & 0xffff, screen().time_until_vblank_end()));
}

TIMER_CALLBACK_MEMBER(zeus2_device::int_timer_callback)
{
	m_irq(ASSERT_LINE);
}

/*************************************
 *  Video startup
 *************************************/


void zeus2_device::device_start()
{
	/* allocate memory for "wave" RAM */
	m_waveram = std::make_unique<uint32_t[]>(WAVERAM0_WIDTH * WAVERAM0_HEIGHT * 8/4);
	m_frameColor = std::make_unique<uint32_t[]>(WAVERAM1_WIDTH * WAVERAM1_HEIGHT * 2);
	m_frameDepth = std::make_unique<int32_t[]>(WAVERAM1_WIDTH * WAVERAM1_HEIGHT * 2);

	/* initialize polygon engine */
	poly = std::make_unique<zeus2_renderer>(this);

	int_timer = timer_alloc(FUNC(zeus2_device::int_timer_callback), this);
	vsync_start_timer = timer_alloc(FUNC(zeus2_device::vsync_start), this);
	vsync_stop_timer = timer_alloc(FUNC(zeus2_device::vsync_stop), this);


	/* save states */
	save_item(NAME(m_atlantis));
	save_item(NAME(m_zeusbase));
	save_item(NAME(m_renderRegs));
	// poly
	save_item(NAME(zeus_cliprect.min_x));
	save_item(NAME(zeus_cliprect.max_x));
	save_item(NAME(zeus_cliprect.min_y));
	save_item(NAME(zeus_cliprect.max_y));
	save_item(NAME(m_palSize));
	save_item(NAME(zeus_matrix));
	save_item(NAME(zeus_trans));
	save_item(NAME(zeus_light));
	save_item(NAME(zeus_texbase));
	save_item(NAME(zeus_quad_size));
	save_pointer(NAME(m_waveram), WAVERAM0_WIDTH * WAVERAM0_HEIGHT * 8 / 4);
	save_pointer(NAME(m_frameColor), WAVERAM1_WIDTH * WAVERAM1_HEIGHT * 2);
	save_pointer(NAME(m_frameDepth), WAVERAM1_WIDTH * WAVERAM1_HEIGHT * 2);
	save_item(NAME(m_pal_table));
	save_item(NAME(m_interpFactor));
	save_item(NAME(m_lightTable));
	save_item(NAME(m_lightTableBase));
	save_item(NAME(m_lightTableSize));
	save_item(NAME(m_curUCodeSrc));
	save_item(NAME(m_curPalTableSrc));
	save_item(NAME(m_texmodeReg));
	// int_timer
	// vsync_start_timer
	save_item(NAME(zeus_fifo));
	save_item(NAME(zeus_fifo_words));
	save_item(NAME(m_fill_color));
	save_item(NAME(m_fill_depth));
	save_item(NAME(m_yScale));
}

void zeus2_device::device_reset()
{
	memset(m_zeusbase, 0, sizeof(m_zeusbase[0]) * 0x80);
	memset(m_renderRegs, 0, sizeof(m_renderRegs[0]) * 0x50);
	std::fill(std::begin(m_lightTable), std::end(m_lightTable), 0);
	m_lightTableBase = m_lightTableSize = 0;
	std::fill(std::begin(zeus_light), std::end(zeus_light), 0.0f);

	m_curUCodeSrc = 0;
	update_ucode_traits();
	m_curPalTableSrc = 0;
	m_palSize = 0;
	m_yScale = 0;
	zeus_fifo_words = 0;
	m_fill_color = 0;
	m_fill_depth = 0xffffff;
	m_texmodeReg = 0;
	zeus_trans[3] = 0.0f;
	m_interpFactor = 0.0f;
}

void zeus2_device::device_post_load()
{
	update_ucode_traits();
	poly->update_palette();
}

#if DUMP_WAVE_RAM
#include <iostream>
#include <fstream>
#endif
void zeus2_device::device_stop()
{
	// also called when the machine fails to start
	if (poly)
		poly->wait("DEVICE_STOP");

#if DUMP_WAVE_RAM
	std::string fileName = "waveram_";
	fileName += machine().system().name;
	fileName += ".bin";
	std::ofstream myfile;
	myfile.open(fileName.c_str(), std::ios::out | std::ios::trunc | std::ios::binary);

	if (myfile.is_open())
		myfile.write((char *)m_waveram.get(), WAVERAM0_WIDTH * WAVERAM0_HEIGHT * 2 * sizeof(uint32_t));
	myfile.close();
#endif
}



/*************************************
 *
 *  Video update
 *
 *************************************/

uint32_t zeus2_device::screen_update(screen_device &screen, bitmap_rgb32 &bitmap, const rectangle &cliprect)
{
	// Wait until configuration is completed before transfering anything
	if (!(m_zeusbase[0x10] & 0x20))
		return 0;

	poly->wait("SCREEN_UPDATE");

	for (int y = cliprect.top(); y <= cliprect.bottom(); y++)
	{
		uint32_t *colorptr = &m_frameColor[frame_addr_from_xy(0, y, false)];
		std::copy(colorptr + cliprect.left(), colorptr + cliprect.right() + 1, &bitmap.pix(y, cliprect.left()));
	}

	return 0;
}



/*************************************
 *
 *  Core read handler
 *
 *************************************/

uint32_t zeus2_device::zeus2_r(offs_t offset)
{
	int logit = (offset != 0x00 && offset != 0x01 &&
		offset != 0x18 && offset != 0x19 && offset != 0x48 && offset != 0x49
		&& offset != 0x54 && offset != 0x58 && offset != 0x59 && offset != 0x5a
		);
	logit &= LOG_REGS;
	uint32_t result = m_zeusbase[offset];

	switch (offset)
	{
		case 0x00:
			// STATUS0
			// 0x20 IFIFO Empty
			// 0x80 IFIFO Full
			result = 0x20;
			break;

		case 0x01:
			// STATUS1
			// 0x00000004 VBLANK
			// 0x40000000 Slave Error
			// 0x80000000 Master Error
			// 0x00000010 DP_ACTIVE
			// 0x00000020 TP_ACTIVE
			// 0x00000040 RP_ACTIVE
			// 0x00040000 EXPY_ACTIVE0
			// 0x00080000 EXPY_ACTIVE1
			/* bit  $000C0070 are tested in a loop until 0 */
			/* bits $00080000 is tested in a loop until 0 */
			// bit $00000004 is the wide blanking interval, not the vsync window: only mwskins reads it,
			// and driving it from vsync is byte-for-byte identical to tying it low
			result = 0x00;
			if (screen().vblank())
				result |= 0x04;
			break;

		case 0x07:
			/* this is needed to pass the self-test in thegrid */
			result = 0x10451998;
			break;

		case 0x18:
			// IFIFO Read Counter
			break;

		case 0x19:
			// MFIFO Read Counter
			break;

		case 0x54:
			// VCOUNT is in unscaled lines. Scale the count back in MAME's fake interlaced mode
			result = ((screen().vpos() >> m_yScale) << 16);
			break;
	}

	if (logit)
		logerror("%s:zeus2_r(%02X) = %08X\n", machine().describe_context(), offset, result);

	return result;
}



/*************************************
 *
 *  Core write handler
 *
 *************************************/

void zeus2_device::zeus2_w(offs_t offset, uint32_t data)
{
	int logit = (offset != 0x08 &&
					 offset != 0x18 && offset != 0x19 && (offset != 0x20 || data != 0) &&
					 offset != 0x35 && offset != 0x36 && offset != 0x37 &&
					 offset != 0x48 && offset != 0x49 && offset != 0x40 && offset != 0x41 && offset != 0x4e &&
					 offset != 0x50 && offset != 0x51 && offset != 0x57 && offset != 0x58 && offset != 0x59 && offset != 0x5a && offset != 0x5e
		);
	logit &= LOG_REGS;
	if (logit)
		logerror("%s:zeus2_w", machine().describe_context());
	zeus2_register32_w(offset, data, logit);
}



/*************************************
 *
 *  Handle register writes
 *
 *************************************/

void zeus2_device::zeus2_register32_w(offs_t offset, uint32_t data, int logit)
{
	uint32_t oldval = m_zeusbase[offset];

	/* always write to low word? */
	m_zeusbase[offset] = data;

	/* log appropriately */
	if (logit) {
		logerror("(%02X) = %08X", offset, data);
	}
	/* handle the update */
	zeus2_register_update(offset, oldval, logit);
}



/*************************************
 *
 *  Update state after a register write
 *
 *************************************/

void zeus2_device::zeus2_register_update(offs_t offset, uint32_t oldval, int logit)
{
	/* handle the writes; only trigger on low accesses */
	switch (offset)
	{
	case 0x08:
		zeus_fifo[zeus_fifo_words++] = m_zeusbase[0x08];
		if (zeus2_fifo_process(zeus_fifo, zeus_fifo_words))
			zeus_fifo_words = 0;

		/* set the interrupt signal to indicate we can handle more */
		// Not sure how much to time to put here
		int_timer->adjust(attotime::from_usec(20));
		break;

	case 0x10:
		// BITS 11 - 10 COL SIZE / BANK FOR WR1
		// BITS 9 - 8   COL SIZE / BANK FOR WR0
		if (logit) logerror("\tSys Setup");
		if (m_zeusbase[0x10] & 0x20)
		{
			int const yScale = (((m_zeusbase[0x39] >> 16) & 0xfff) < 0x100) ? 0 : 1;
			// the scale sets the row length of the render window
			if (yScale != m_yScale)
				poly->wait("RENDER_WINDOW");
			m_yScale = yScale;
			int hor = ((m_zeusbase[0x34] & 0xffff) - (m_zeusbase[0x33] >> 16)) << m_yScale;
			int ver = ((m_zeusbase[0x35] & 0xffff) + 1) << m_yScale;
			// both totals are held less one
			int vtotal = ((m_zeusbase[0x37] & 0xffff) + 1) << m_yScale;
			int htotal = ((m_zeusbase[0x34] >> 16) + 1) << m_yScale;
			rectangle visarea(0, hor - 1, 0, ver - 1);
			// Dot clock is the PLL's 100MHz VCO (video clock x3/2) over reg 0x31's divider, held less one
			// m_yScale doubles both totals here, so x4 keeps the field rate
			const XTAL dotclk = ZEUS2_VIDEO_CLOCK * 3 / 2 / (((m_zeusbase[0x31] >> 16) & 0xff) + 1) * (m_yScale ? 4 : 1);
			screen().configure(htotal, vtotal, visarea, attotime::from_ticks(htotal * vtotal, dotclk));
			zeus_cliprect = visarea;
			zeus_cliprect.set_origin(0, zeus_cliprect.top());
			// re-time vertical sync against the mode just programmed
			rearm_vsync();
		}
		break;

	case 0x11:
		if (logit) logerror("\tHost Interface Setup");
		break;

	case 0x12:
		if (logit) logerror("\tPLL Setup");
		break;

	case 0x13:
		if (logit) logerror("\tZeus Test Out");
		break;

	case 0x20:
		zeus2_pointer_write(m_zeusbase[0x20] >> 24, (m_zeusbase[0x20] & 0xffffff), logit);
		break;

	case 0x22:
		if (logit) logerror("\tRend Setup 0");
		break;

	case 0x23:
		if (logit) logerror("\tRend Setup 1");
		break;

	case 0x24:
		// 0x601 == test mode
		if (logit) logerror("\tRend Setup 4");
		break;

	case 0x2a:
		// 0x000000c0 = bilinear off
		if (logit) logerror("\tRend Force Off");
		break;

	case 0x2b:
		if (logit) logerror("\tRend Force On");
		break;

	case 0x2c:
		if (logit) logerror("\tRend AE Flag");
		break;

	case 0x2d:
		if (logit) logerror("\tRend AF Flag");
		break;

	case 0x2f:
		if (logit) logerror("\tPixel Proc Setup");
		break;


	case 0x30:
		if (logit) logerror("\tCRT Controller Setup = %08X", m_zeusbase[offset]);
		break;

	case 0x31:
		if (logit) logerror("\tDotClk Sel 1 : DotClk Sel 2 = %08X", m_zeusbase[offset]);
		break;
	case 0x32:
		if (logit) logerror("\tHSync End = %i HSync Start = %i", (m_zeusbase[offset] >> 16), m_zeusbase[offset] & 0xffff);
		break;
	case 0x33:
		if (logit) logerror("\tHBlank End = %i Update Start = %i", (m_zeusbase[offset] >> 16), m_zeusbase[offset] & 0xffff);
		break;
	case 0x34:
		if (logit) logerror("\tHTotal = %i HBlank Start = %i", (m_zeusbase[offset] >> 16), m_zeusbase[offset] & 0xffff);
		break;
	case 0x35:
		if (logit) logerror("\tVSync Start = %i VBlank Start = %i", (m_zeusbase[offset] >> 16), m_zeusbase[offset] & 0xffff);
		break;
	case 0x36:
		if (logit) logerror("\tVTotal = %i VSync End = %i", (m_zeusbase[offset] >> 16), m_zeusbase[offset] & 0xffff);
		break;
	case 0x37:
		if (logit) logerror("\tVTotal = %i", m_zeusbase[offset]);
		break;
	case 0x38:
	{
		uint32_t temp = m_zeusbase[0x38];
		m_zeusbase[0x38] = oldval;
		screen().update_partial(screen().vpos());
		log_fifo = machine().input().code_pressed(KEYCODE_L) | ALWAYS_LOG_FIFO;
		m_zeusbase[0x38] = temp;
	}
	break;
	case 0x39:
		if (logit) logerror("\tLine Length = %i FIFO AF = %i FIFO AE = %i", (m_zeusbase[offset] >> 16) & 0xfff, (m_zeusbase[offset] >> 8) & 0xff, m_zeusbase[offset] & 0xff);
		break;

	case 0x40: case 0x41: case 0x48: case 0x49: case 0x4e:
		if (offset == 0x41) {
			// mwskinsa (atlantis) writes 0xffffffff and expects 0x1fff03ff to be read back
			m_zeusbase[0x41] &= 0x1fff03ff;
		}
		/*
		m_zeusbase[0x4e] :
		    bit 0 - 1 : which register triggers write through
		    bit 3 : enable write through via these registers
		    bit 4 : seems to be set during reads, when 0x41 is used for latching
		    bit 6 : enable autoincrement on write through
		*/
		if ((offset & 0xf) == (m_zeusbase[0x4e] & 0xf)) {
			// If the address is auto-increment then don't load new value
			// In reality address is latched by a write to 0x40
			if (offset == 0x41 && (m_zeusbase[0x4e] & 0x40)) {
				m_zeusbase[0x41] = oldval;
			}

			int code = (m_zeusbase[0x40] >> 16) & 0xf;
			switch (code) {
			case 0:
				// NOP
				break;
			case 1:
				// Special mode register write
				logerror("\t-- Special Mode Write: [4e]: %08X [40]: %08X [41]: %08x [48]: %08x [49]: %08x\n", m_zeusbase[0x4e], m_zeusbase[0x40], m_zeusbase[0x41], m_zeusbase[0x48], m_zeusbase[0x49]);
				break;
			case 2:
			{
				/* Read waveram0 */
				const uint32_t *src = waveram0_ptr_from_expanded_addr(m_zeusbase[0x41]);
				m_zeusbase[0x48] = WAVERAM_READ32(src, 0);
				m_zeusbase[0x49] = WAVERAM_READ32(src, 1);

				if (m_zeusbase[0x4e] & 0x40)
				{
					m_zeusbase[0x41]++;
					m_zeusbase[0x41] += (m_zeusbase[0x41] & 0x400) << 6;
					m_zeusbase[0x41] &= ~0xfc00;
				}
			}
			break;
			case 4:
			{
				// Load pal table from RGB555
				if (logit)
					logerror("\t-- pal table rgb555 load: control: %08X addr: %08X", m_zeusbase[0x40], m_zeusbase[0x41]);
				m_curPalTableSrc = (m_zeusbase[0x41] % WAVERAM0_WIDTH) + ((m_zeusbase[0x41] >> 16) % WAVERAM0_HEIGHT) * WAVERAM0_WIDTH;
				uint32_t *dataPtr = waveram0_ptr_from_expanded_addr(m_zeusbase[0x41]);
				load_pal_table(dataPtr, m_zeusbase[0x40], logit);
			}
			break;
			case 5:
			{
				// Zeus microcode burst from waveram
				if (logit)
					logerror("\t-- ucode load: control: %08X addr: %08X", m_zeusbase[0x40], m_zeusbase[0x41]);
				if (((m_zeusbase[0x40] >> 24) & 0xff) >= 0xc0) {
					load_light_table(waveram0_ptr_from_expanded_addr(m_zeusbase[0x41]), m_zeusbase[0x40], logit);
				}
				else {
					// the microcode is not executed, its address tells which routine it is
					m_curUCodeSrc = m_zeusbase[0x41];
					update_ucode_traits();
					// Zeus Quad Size
					if (m_system == THEGRID) {
						switch (m_curUCodeSrc) {
						case 0x000000037:
							// pm4dl: mfifo quads dynamic light
							zeus_quad_size = 14;
							if (logit) logerror(" pm4dl quad size %d\n", zeus_quad_size);
							break;
						case 0x0000000b3:
							// pm4sl: mfifo quads static light
							zeus_quad_size = 12;
							if (logit) logerror(" pm4sl quad size %d\n", zeus_quad_size);
							break;
						case 0x00000015d:
							// pm4nl: mfifo quads no light
							zeus_quad_size = 10;
							if (logit) logerror(" pm4nl quad size %d\n", zeus_quad_size);
							break;
						case 0x0000001d5:
							// pm4nluv: mfifo quads no light (tga and uv variants)
							zeus_quad_size = 10;
							if (logit) logerror(" pm4nluv pm4nl_tga quad size %d\n", zeus_quad_size);
							break;
						case 0x000000266:
							// pm3dli: mfifo trimesh dynamic light interpolation
							zeus_quad_size = 8;
							if (logit) logerror(" pm3dli quad size %d\n", zeus_quad_size);
							break;
						case 0x0000002e9:
							// px3sl: xfifo trimesh static light
							zeus_quad_size = 10;
							if (logit) logerror(" px3sl quad size %d\n", zeus_quad_size);
							break;
						case 0x000000343:
							// blit24: The Grid direct rendering
							// Really should be 128 but this works
							zeus_quad_size = 512;
							if (logit) logerror(" blit24 quad size %d\n", zeus_quad_size);
							break;
						default:
							zeus_quad_size = 10;
							logerror(" unknown quad size from source [41]=%08X\n", m_curUCodeSrc);
							break;
						}
					}
					else if (m_system == CRUSNEXO) {
						switch (m_curUCodeSrc) {
						case 0x0000000c0:
							// pm4nl: unlit quads, thegrid's 0x15d
							zeus_quad_size = 10;
							if (logit) logerror(" c0 quad size %d\n", zeus_quad_size);
							break;
						case 0x000000136:
							// pm4dl: quads with vertex normals, thegrid's 0x037
							zeus_quad_size = 14;
							if (logit) logerror(" 136 quad size %d\n", zeus_quad_size);
							break;
						case 0x0000001ba:
							// pm4nl variant for the color-keyed car pass
							zeus_quad_size = 10;
							if (logit) logerror(" 1ba quad size %d\n", zeus_quad_size);
							break;
						case 0x00000022b:
							// pm4sl: quads with baked light, thegrid's 0x0b3
							zeus_quad_size = 12;
							if (logit) logerror(" 22b quad size %d\n", zeus_quad_size);
							break;
						case 0x00000029b:
							// pm4sl variant that scales the light by the cross-fade level
							zeus_quad_size = 12;
							if (logit) logerror(" 29b quad size %d\n", zeus_quad_size);
							break;
						case 0x000000324:
							// pm4sl variant
							zeus_quad_size = 12;
							if (logit) logerror(" 324 quad size %d\n", zeus_quad_size);
							break;
						default:
							zeus_quad_size = 10;
							logerror(" unknown quad size from source [41]=%08X\n", m_curUCodeSrc);
							break;
						}

					}
					else {
						switch (m_curUCodeSrc) {
						case 0x000000000:
							zeus_quad_size = 14;
							if (logit) logerror(" 00 quad size %d\n", zeus_quad_size);
							break;
						case 0x00000002d:
							zeus_quad_size = 14;
							if (logit) logerror(" 2d quad size %d\n", zeus_quad_size);
							break;
						case 0x0000001aa:
							// Direct frame buffer access, render data is rgb565
							zeus_quad_size = 14;
							if (logit) logerror(" 1aa quad size %d\n", zeus_quad_size);
							break;
						default:
							zeus_quad_size = 14;
							logerror(" unknown quad size from source [41]=%08X\n", m_curUCodeSrc);
							break;
						}

					}
				}
				if (logit) {
					uint32_t *wavePtr = waveram0_ptr_from_expanded_addr(m_zeusbase[0x41]);
					uint32_t waveData;
					int size = m_zeusbase[0x40] & 0xff;
					logerror("\n Setup size=%d [40]=%08X [41]=%08X [4e]=%08X\n", zeus_quad_size, m_zeusbase[0x40], m_zeusbase[0x41], m_zeusbase[0x4e]);
					for (int i = 0; i <= size; ++i) {
						if (m_zeusbase[0x41] < 0xc0) {
							waveData = wavePtr[1];
							logerror(" %08X", waveData);
							waveData = wavePtr[0];
							logerror("%08X", waveData);
						}
						else {
							waveData = wavePtr[0];
							logerror(" %08X", waveData);
							waveData = wavePtr[1];
							logerror(" %08X", waveData);
						}
						wavePtr += 2;
					}
				}
			}
			break;
			// 6: model FIFO burst from waveram
			case 9:
			{
				// Waveram Write
				uint32_t *dest = waveram0_ptr_from_expanded_addr(m_zeusbase[0x41]);
				poly->wait("WAVERAM_WRITE");
				WAVERAM_WRITE32(dest, 0, m_zeusbase[0x48]);
				WAVERAM_WRITE32(dest, 1, m_zeusbase[0x49]);
				if (logit)
					logerror("\t[41]=%08X [4E]=%08X", m_zeusbase[0x41], m_zeusbase[0x4e]);

				if (m_zeusbase[0x4e] & 0x40)
				{
					m_zeusbase[0x41]++;
					m_zeusbase[0x41] += (m_zeusbase[0x41] & 0x400) << 6;
					m_zeusbase[0x41] &= ~0xfc00;
				}
			}
			break;
			default:
			{
				logerror("\t-- unknown code (%d): [4e]: %08X [40]: %08X [41]: %08x [48]: %08x [49]: %08x\n", code, m_zeusbase[0x4e], m_zeusbase[0x40], m_zeusbase[0x41], m_zeusbase[0x48], m_zeusbase[0x49]);
			}
			break;
			}
		}
		break;

	case 0x50: case 0x51: case 0x58: case 0x59: case 0x5a: case 0x5b: case 0x5e:
		// m_zeusbase[0x5e]:
		// bits 3:0 select which offset triggers an access
		// bit 4:   clear error
		// bit 5:   24 bit (1) / 32 bit mode (0)
		// bit 6:   enable autoincrement wave address
		// bit 7    autoincrement desination address?
		// bit 8    autoincrement row/col address by 1 (0) or 2 (1)
		if ((offset & 0xf) == (m_zeusbase[0x5e] & 0xf)) {

			int code = (m_zeusbase[0x50] >> 16) & 0xf;

			// If the address is auto-increment then don't load new value
			// In reality address is latched by a write to 0x50
			if (offset == 0x51 && (m_zeusbase[0x5e] & 0x40)) {
				m_zeusbase[0x51] = oldval;
			}

			switch (code) {
			case 0:
				// NOP
				break;
			case 1:
				// SGRAM Special Mode Register Write
				if (m_zeusbase[0x51] == 0x00200000) {
					// SGRAM Mask Register
					if ((m_zeusbase[0x58] & m_zeusbase[0x59] & m_zeusbase[0x5a]) != 0xffffffff)
						logerror("zeus2_register_update: Warning! Mask Register not equal to 0xffffffff\n");
				}
				if (m_zeusbase[0x51] == 0x00400000) {
					// SGRAM Color Register.  R5E bit 5 packs 24 bit color with 24 bit depth,
					// otherwise it is 32 bit color with 16 bit depth.
					bool mode24 = m_zeusbase[0x5e] & 0x20;
					if (mode24) {
						m_fill_color = m_zeusbase[0x58] & 0xffffff;
						m_fill_depth = ((m_zeusbase[0x59] & 0xffff) << 8) | (m_zeusbase[0x58] >> 24);
					}
					else {
						m_fill_color = m_zeusbase[0x58];
						m_fill_depth = (m_zeusbase[0x5a] & 0xffff) << 8;
					}
					if (m_zeusbase[0x58] != m_zeusbase[mode24 ? 0x5a : 0x59])
						logerror("zeus2_register_update: Warning! Different fill colors are set.\n");
					if (logit)
						logerror(" -- Setting fill color = %06X depth = %06X ", m_fill_color, m_fill_depth);
				}
				break;
			case 0x2:
				frame_read();
				break;
			case 0x8:
			{
				// Fast clear
				// Atlantis: 0x00983FFF => clear entire frame buffer, 0x00981FFF => clear one frame
				// crusnexo: 0x007831FF => clear one frame
				// thegrid:  0x008831FF => clear one frame
				// thegrid:  0x0079FFFF => clear entire frame buffer at 51=0 then 51=00800000, only seen at initial tests in thegrid
				uint32_t addr = frame_addr_from_phys_addr(m_zeusbase[0x51]);
				uint32_t numPixels = (m_zeusbase[0x50] & 0xffff) + 1;
				numPixels *= 0x10;
				if (m_zeusbase[0x50] & 0x10000) {
					addr = 0x0;
					numPixels = WAVERAM1_WIDTH * WAVERAM1_HEIGHT * 8;
				}
				if (logit)
					logerror(" -- Clearing buffer: numPixels: %08X addr: %08X reg51: %08X", numPixels, addr, m_zeusbase[0x51]);
				// SGRAM block write: the data registers enable the columns, and 0 keeps their contents
				bool const clear_color = m_zeusbase[0x58] != 0;
				bool const clear_depth = m_zeusbase[BIT(m_zeusbase[0x5e], 5) ? 0x59 : 0x5a] != 0;
				poly->wait("FRAME_CLEAR");
				for (int count = 0; count < numPixels; count++) {
					// crusnexo's fill wraps around the frame buffer
					uint32_t const pixel = (addr + count) & (WAVERAM1_WIDTH * WAVERAM1_HEIGHT * 2 - 1);
					if (clear_color)
						m_frameColor[pixel] = m_fill_color;
					if (clear_depth)
						m_frameDepth[pixel] = m_fill_depth << DEPTH_EXTRA_BITS;
				}
			}
			break;
			case 0x9:
			{
				// Fast fill from local regs
				uint32_t numDWords = (m_zeusbase[0x50] & 0xffff) + 1;
				// Set autoincrement
				if (numDWords>1)
					m_zeusbase[0x5e] |= 0x40;
				if (logit && numDWords > 1)
					logerror(" -- Filling buffer: numDWords: %08X addr: %08X reg50: %08X reg5e: %08X\n", numDWords, m_zeusbase[0x51], m_zeusbase[0x50], m_zeusbase[0x5e]);
				for (int dword = 0; dword < numDWords; dword++)
					frame_write();
			}
			break;
			default:
				logerror("unknown code = %x offset = %x", code, offset);
				break;
			}
		}
		break;

		// 0x60, 0x61, 0x62 Translation matrix, set using fifo command

	case 0x60: case 0x61: case 0x62: case 0x63:
		zeus_trans[offset & 3] = convert_float(m_zeusbase[offset]);
		if (logit)
			logerror("\tMAC Trans%d = %8.2f", offset & 3, reinterpret_cast<float&>(m_zeusbase[offset]));
		break;

	case 0x64:
		if (logit)
			logerror("\tMAC Offset");
		break;

	case 0x65:
		if (logit)
			logerror("\tMAC Offset");
		break;

	case 0x66:
		if (logit)
			logerror("\tMultiply Offset");
		break;

	case 0x67:
		if (logit)
			logerror("\tMath MAC Setup");
		break;

	case 0x68:
		if (logit)
			logerror("\tALU Float Offset");
		break;

	case 0x6A:
		if (logit)
			logerror("\tALU RegC X_OFF = %8.2f", reinterpret_cast<float&>(m_zeusbase[offset]));
		break;

	case 0x6B:
		if (logit)
			logerror("\tALU RegD Y_OFF = %8.2f", reinterpret_cast<float&>(m_zeusbase[offset]));
		break;

	case 0x6c:
		if (logit)
			logerror("\tALU Inv Offset");
		break;

	case 0x6f:
		if (logit)
			logerror("\tLight Table Setup Page: %02X Mask: %02X", (m_zeusbase[offset] >> 8) & 0xff, m_zeusbase[offset] & 0xff);
		break;

	case 0x76:
		if (logit)
			logerror("\tMath Comp Reg0 XClip = %8.2f", reinterpret_cast<float&>(m_zeusbase[offset]));
		break;

	case 0x77:
		if (logit)
			logerror("\tMath Comp Reg1 YClip = %8.2f", reinterpret_cast<float&>(m_zeusbase[offset]));
		break;

	case 0x78:
		if (logit)
			logerror("\tMath Comp Reg2 ZClip = %8.2f", reinterpret_cast<float&>(m_zeusbase[offset]));
		break;

	case 0x79:
		if (logit)
			logerror("\tMath Comp Reg3 YRange = %8.2f", reinterpret_cast<float&>(m_zeusbase[offset]));
		break;

	case 0x7a:
		if (logit)
			logerror("\tMath Conditional Branch Setup");
		break;

	case 0x7c:
		if (logit)
			logerror("\tMath Compare Setup 1");
		break;

	case 0x7D:
		if (logit)
			logerror("\tMath FIFO AF / AE Input FIFO AF / AE");
		break;

	case 0x7f:
		if (logit)
			logerror("\tMath Setup Reg");
		break;

	}
	if (logit)
		logerror("\n");
}

/*************************************
*  Load pal table from waveram
*************************************/
void zeus2_device::load_pal_table(const uint32_t *wavePtr, uint32_t ctrl, int logit)
{
	m_palSize = ((ctrl & 0xffff) + 1) * 4;
	uint32_t const addr = (ctrl >> 24) << 1;
	uint32_t const end = std::min<uint32_t>(addr + m_palSize, std::size(m_pal_table));
	for (uint32_t i = addr; i < end; i++)
		m_pal_table[i] = conv_rgb555_to_rgb32(WAVERAM_READ16(wavePtr, i - addr));
	poly->update_palette();
	if (logit) {
		logerror("\ntable: ");
		for (uint32_t i = addr; i < end; i++)
			logerror(" %08X", m_pal_table[i]);
		logerror("\n");
	}
}

// ucode pages 0xc0 and up hold the light table, as IEEE floats
void zeus2_device::load_light_table(const uint32_t *wavePtr, uint32_t ctrl, int logit)
{
	uint32_t const count = ctrl & 0xffff;
	uint32_t const addr = (((ctrl >> 24) & 0xff) - 0xc0) << 1;
	for (uint32_t i = 0; i <= count * 2 + 1 && addr + i < std::size(m_lightTable); i++)
		m_lightTable[addr + i] = WAVERAM_READ32(wavePtr, i);
	m_lightTableBase = addr;
	m_lightTableSize = (count + 1) * 2;
	if (logit)
		logerror("\t-- light table loaded");
}

void zeus2_device::update_ucode_traits()
{
	bool const grid = m_system == THEGRID;
	m_ucodeTraits.depth_offset = grid && (m_curUCodeSrc == 0x15d || m_curUCodeSrc == 0x1d5);
	m_ucodeTraits.limit_y = grid && m_curUCodeSrc == 0x0b3;
	m_ucodeTraits.exact_slopes = grid && (m_curUCodeSrc == 0x0b3 || m_curUCodeSrc == 0x266);
	m_ucodeTraits.fade_light_by_z = grid && m_curUCodeSrc == 0x0b3;
	m_ucodeTraits.scale_light = m_system == CRUSNEXO && m_curUCodeSrc == 0x29b;
	m_ucodeTraits.far_depth = m_system == CRUSNEXO && m_curUCodeSrc == 0x324;
}

/*************************************
 *
 *  Process the FIFO
 *
 *************************************/

void zeus2_device::zeus2_pointer_write(uint8_t which, uint32_t value, int logit)
{
	// overlapping polygons are drawn in order only within one render window
	if ((which == 0x03 || which == 0x04) && value != m_renderRegs[which])
		poly->wait("RENDER_WINDOW");
	if (which<0x50)
		m_renderRegs[which] = value;

	switch (which)
	{
		case 0x01:
			// Limit to 12 bits
			m_renderRegs[which] &= 0xfff;
			zeus_cliprect.max_x = m_renderRegs[which];
			if (logit)
				logerror("\t(R%02X) = %4i Rend XClip", which & 0xfff, value);
			break;

		case 0x02:
			// Limit to 12 bits
			m_renderRegs[which] &= 0xfff;
			zeus_cliprect.max_y = m_renderRegs[which];
			if (logit)
				logerror("\t(R%02X) = %4i Rend YClip", which & 0xfff, value);
			break;

		case 0x03:
			if (logit)
				logerror("\t(R%02X) = %06x Rend XOffset", which, value);
			break;

		case 0x04:
			if (logit)
				logerror("\t(R%02X) = %06x Rend YOffset", which, value);
			break;

		case 0x05:
			zeus_texbase = value % (WAVERAM0_HEIGHT * WAVERAM0_WIDTH);
			if (logit)
				logerror("\t(R%02X)  texbase = %06x", which, zeus_texbase);
			break;

		case 0x06:
			if (logit)
				logerror("\t(R%02X) = %06x Solid Fill Color", which, value);
			break;

		case 0x07:
			if (logit)
				logerror("\t(R%02X)  Texel Mask = %06x", which, value);
			break;

		case 0x08:
			{
				int blockNum = m_renderRegs[0x9];
				const uint32_t *dataPtr = WAVERAM_BLOCK0(blockNum);
				if (logit)
					logerror("\t(R%02X) = %06x PAL Control Load Table Byte Addr = %08X", which, value, blockNum * 8);
				m_curPalTableSrc = m_renderRegs[0x9];
				load_pal_table(dataPtr, m_renderRegs[0x8], logit);
			}
			break;

		case 0x09:
			if (logit) logerror("\t(R%02X) = %06x PAL Addr", which, value);
			break;

		case 0x0a:
			if (logit) logerror("\t(R%02X) = %4i Pixel ALU IntA", which, value);
			break;

		case 0x0b:
			if (logit) logerror("\t(R%02X) = %4i Pixel ALU IntB (Obj Light Color)", which, value);
			break;

		case 0x0c:
			if (logit) logerror("\t(R%02X) = %4i Pixel ALU IntC (Translucency FG)", which, value);
			break;

		case 0x0d:
			if (logit) logerror("\t(R%02X) = %4i Pixel ALU IntD (Translucency BG)", which, value);
			break;

		case 0x11:
			if (logit) logerror("\t(R%02X)  Texel Setup = %06x", which, value);
			break;

		case 0x12:
			if (logit) logerror("\t(R%02X)  Pixel FIFO Setup = %06x", which, value);
			break;

		case 0x14:
			if (logit) logerror("\t(R%02X) = %06x ZBuf Control", which, value);
			break;

		case 0x15:
			if (logit) logerror("\t(R%02X) = %06X ZBuf Tolerance", which, value);
			break;

		case 0x40:
			// 0x004000 no shading
			// 0x024004 gouraud shading
			if (logit) logerror("\t(R%02X) = %06x Pixel ALU Control", which, value);
			break;

		case 0xff:
			// Reset???
			if (logit) logerror("\tRender Reset");
			break;

		default:
			if (logit) logerror("\t(R%02X) = %06x", which, value);
			break;
	}
}

/*************************************
 *  Process the FIFO
 *************************************/

bool zeus2_device::zeus2_fifo_process(const uint32_t *data, int numwords)
{
	int dataoffs = 0;

	// Increment ififo counter
	m_zeusbase[0x18]++;

	/* handle logging */
	switch (data[0] >> 24)
	{
		// 0x00: write 32-bit value to low registers
	case 0x00:
		// Ignore the all zeros commmand
		if (((data[0] >> 16) & 0x7f) == 0x0) {
			if (log_fifo && (data[0] & 0xfff) != 0x2c0)
				log_fifo_command(data, numwords, " -- ignored\n");
			return true;
		}
		// Drop through to 0x05 command
		[[fallthrough]];
	/* 0x05: write 32-bit value to low registers */
	case 0x05:
		if (numwords < 2)
			return false;
		if (log_fifo)
			log_fifo_command(data, numwords, " -- reg32");
		if (((data[0] >> 16) & 0x7f) != 0x08)
			zeus2_register32_w((data[0] >> 16) & 0x7f, data[1], log_fifo);
		break;

		/* 0x08: set matrix and point (thegrid) */
		case 0x08:
			if (numwords < 14)
				return false;
			zeus_trans[3] = convert_float(data[1]);
			dataoffs = 1;
			[[fallthrough]];
		/* 0x07: set matrix and point (crusnexo) */
		case 0x07:
			if (numwords < 13)
				return false;

			/* extract the matrix from the raw data */
			zeus_matrix[0][0] = convert_float(data[dataoffs + 1]);
			zeus_matrix[0][1] = convert_float(data[dataoffs + 2]);
			zeus_matrix[0][2] = convert_float(data[dataoffs + 3]);
			zeus_matrix[1][0] = convert_float(data[dataoffs + 4]);
			zeus_matrix[1][1] = convert_float(data[dataoffs + 5]);
			zeus_matrix[1][2] = convert_float(data[dataoffs + 6]);
			zeus_matrix[2][0] = convert_float(data[dataoffs + 7]);
			zeus_matrix[2][1] = convert_float(data[dataoffs + 8]);
			zeus_matrix[2][2] = convert_float(data[dataoffs + 9]);

			/* extract the translation point from the raw data */
			zeus_trans[0] = convert_float(data[dataoffs + 10]);
			zeus_trans[1] = convert_float(data[dataoffs + 11]);
			zeus_trans[2] = convert_float(data[dataoffs + 12]);

			if (log_fifo)
			{
				log_fifo_command(data, numwords, "\n");
				logerror("\t\tmatrix ( %8.2f %8.2f %8.2f ) ( %8.2f %8.2f %8.2f ) ( %8.2f %8.2f %8.2f )\n\t\ttrans_vector %8.2f %8.2f %8.5f %8.2f\n",
						(double) zeus_matrix[0][0], (double) zeus_matrix[0][1], (double) zeus_matrix[0][2],
						(double) zeus_matrix[1][0], (double) zeus_matrix[1][1], (double) zeus_matrix[1][2],
						(double) zeus_matrix[2][0], (double) zeus_matrix[2][1], (double) zeus_matrix[2][2],
						(double) zeus_trans[0], (double) zeus_trans[1], (double) zeus_trans[2], (double)zeus_trans[3]);
			}
			break;

		/* 0x15: set point only (thegrid) */
		/* 0x16: set point only (crusnexo) */
		// 0x10: atlantis
		case 0x10:
		case 0x15:
		case 0x16:
			if (numwords < 4)
				return false;

			/* extract the translation point from the raw data */
			zeus_trans[0] = convert_float(data[1]);
			zeus_trans[1] = convert_float(data[2]);
			zeus_trans[2] = convert_float(data[3]);

			if (log_fifo)
			{
				log_fifo_command(data, numwords, "\n");
				logerror("\t\ttrans_vector %8.2f %8.2f %8.2f %8.2f\n",
					(double)zeus_trans[0], (double)zeus_trans[1], (double)zeus_trans[2], (double)zeus_trans[3]);
			}
			break;

		// thegrid's 0x1c skips the first value of 0x1b, 0x1d the first two
		// 0x14: atlantis
		// 0x1c: crusnexo
		case 0x14:
		case 0x1b:
		case 0x1c:
		case 0x1d:
			if (m_system == THEGRID)
				dataoffs = std::max(int(data[0] >> 24) - 0x1b, 0);
			if (numwords < 4 - dataoffs)
				return false;
			for (int i = dataoffs; i < 3; i++)
				zeus_light[i] = convert_float(data[1 + i - dataoffs]);
			if (log_fifo)
			{
				log_fifo_command(data, numwords, " -- Set light vector\n");
				logerror("\t\tlight_vector %8.2f %8.2f %8.2f\n",
					(double)zeus_light[0], (double)zeus_light[1], (double)zeus_light[2]);
			}
			break;

		/* 0x23: render model in waveram (thegrid) */
		/* 0x24: render model in waveram (crusnexo) */
		// 0x17: ??? (atlantis)
		case 0x17:
		case 0x23:
		case 0x24:
			if (numwords < 2)
				return false;
			if (log_fifo)
				log_fifo_command(data, numwords, "");
			zeus2_draw_model(data[1], data[0] & 0xffff, log_fifo);
			break;

		// 0x2d; set direct render pixels location (atlantis)
		case 0x2d:
			if (numwords < 2)
				return false;
			if (log_fifo)
				log_fifo_command(data, numwords, "\n");
			// Need to figure how the 0x40 gets there
			m_zeusbase[0x5e] = (data[0] << 16) | 0x40;
			m_zeusbase[0x51] = data[1];
			break;

		/* 0x31: sync pipeline? (thegrid) */
		/* 0x32: sync pipeline? (crusnexo) */
		// 0x25 ?? (atlantis)
		case 0x25:
		case 0x31:
		case 0x32:
			if (log_fifo)
				log_fifo_command(data, numwords, " wait for renderer idle \n");
			break;

		/* 0x38: direct render quad (crusnexo) */
		// 0x38: direct write to frame buffer (atlantis)
		case 0x38:
			if (m_curUCodeSrc == 0x1aa) {
				if (numwords < 3)
					return false;
				// mwskins direct write to frame buffer
				m_zeusbase[0x58] = conv_rgb555_to_rgb32((uint16_t)data[1]);
				m_zeusbase[0x59] = conv_rgb555_to_rgb32((uint16_t)(data[1] >> 16));
				frame_write();
				m_zeusbase[0x58] = conv_rgb555_to_rgb32((uint16_t)data[2]);
				m_zeusbase[0x59] = conv_rgb555_to_rgb32((uint16_t)(data[2] >> 16));
				frame_write();
				if (((m_zeusbase[0x51] & 0xff) == 2) && log_fifo)
					log_fifo_command(data, numwords, "\n");
			}
			else if (numwords < 12) {
				return false;
			}
			else {
				if (log_fifo)
					log_fifo_command(data, numwords, "\n");
				poly->zeus2_draw_direct_quad(data, log_fifo);
			}
			break;

			// thegrid
		case 0xb7:
			if (numwords < 2)
				return false;
			m_interpFactor = convert_float(data[1]);
			if (log_fifo)
			{
				log_fifo_command(data, numwords, " -- Set interp factor\n");
				logerror("\t\tdata %8.5f\n", (double)m_interpFactor);
			}
			break;

		default:
			logerror("Unknown command %08X\n", data[0]);
			if (log_fifo)
				log_fifo_command(data, numwords, "\n");
			break;
	}
	return true;
}

/*************************************
 *  Draw a model in waveram
 *************************************/

void zeus2_device::zeus2_draw_model(uint32_t baseaddr, uint16_t count, int logit)
{
	uint32_t databuffer[512];
	int databufcount = 0;
	uint32_t texdata = 0;

	if (logit)
		logerror(" -- model @ %08X, len %04X, palSrc %08x, rendSrc %08x\n", baseaddr, count, m_curPalTableSrc, m_curUCodeSrc);

	if (count > 0xc800)
		fatalerror("Extreme count\n");

	while (baseaddr != 0)
	{
		const uint32_t *base = waveram0_ptr_from_expanded_addr(baseaddr);
		int curoffs;

		/* reset the objdata address */
		baseaddr = 0;

		/* loop until we run out of data */
		for (curoffs = 0; curoffs <= count; curoffs++)
		{
			int countneeded = 2;
			uint8_t cmd;

			/* accumulate 2 words of data */
			databuffer[databufcount++] = WAVERAM_READ32(base, curoffs * 2 + 0);
			databuffer[databufcount++] = WAVERAM_READ32(base, curoffs * 2 + 1);

			/* if this is enough, process the command */
			cmd = databuffer[0] >> 24;

			if ((cmd == 0x38) || (cmd == 0x2d) || (cmd == 0xa7) || (cmd == 0xaf)) {
				countneeded = zeus_quad_size;
			}
			if (databufcount == countneeded)
			{
				// Increment mfifo counter
				m_zeusbase[0x19] += databufcount;

				/* handle logging of the command */
				if (logit)
				{
					if (cmd != 0x00 || (cmd == 0x00 && curoffs == count)) {
						logerror("\t");
						// Limit logging to 16 words
						for (int offs = 0; offs < databufcount && offs < 16; offs++)
							logerror("%08X ", databuffer[offs]);
						logerror("-- ");
					}
				}

				/* handle the command */
				switch (cmd)
				{
					case 0x00: // crusnexo
						if (logit && curoffs == count)
							logerror(" end cmd 00\n");
						[[fallthrough]];
					case 0x21:  /* thegrid */
					case 0x22:  /* crusnexo */
						// Sets 0x68 (uv float offset) and texture line and mode
						// In reality this sets internal registers that are used in the
						// zeus2 microcode to set these registers
						m_zeusbase[0x68] = (databuffer[0] >> 16) & 0xff;
						texdata = databuffer[1];
						if (logit)
							logerror(" (0x68)=%02X texMode=%08X\n", m_zeusbase[0x68], texdata);
						break;

					case 0x31:  /* thegrid */
						if (logit)
							logerror("wait for renderer not active\n");
						break;

					case 0x29:  // atlantis
					case 0x35:  /* thegrid */
					case 0x36:  /* crusnexo */
						if (logit)
							logerror("reg32");
						zeus2_register32_w((databuffer[0] >> 16) & 0x7f, databuffer[1], logit);
						break;

					case 0x2d:  // atlantis
						poly->zeus2_draw_quad(databuffer, texdata, logit);
						break;

					case 0x38:  /* crusnexo/thegrid */
						if (zeus_quad_size == 8) {
							// pm3dli, thegrid's trimesh ucode
							poly->zeus2_draw_mesh_vertex(databuffer, texdata, cmd, logit);
						}
						else if (m_system==THEGRID && m_curUCodeSrc==0x00000343) {
							if (logit)
								logerror("direct write [57]=%08X [51]==%08X\n", m_zeusbase[0x57], m_zeusbase[0x51]);
							// Direct write to frame buffer
							for (int subIndex = 0; subIndex < zeus_quad_size / 2; ++subIndex) {
								m_zeusbase[0x5a] = databuffer[subIndex * 2 + 1] & 0xffffff;
								m_zeusbase[0x58] = databuffer[subIndex * 2 + 0] & 0xffffff;
								frame_write();
							}
						}
						else {
							poly->zeus2_draw_quad(databuffer, texdata, logit);
						}
						break;

					// thegrid: triangle mesh, pm3dli
					case 0xa7:
					case 0xaf:
						poly->zeus2_draw_mesh_vertex(databuffer, texdata, cmd, logit);
						break;

					default:
						if (logit)
							logerror("unknown model data\n");
						break;
				}

				/* reset the count */
				databufcount = 0;
			}
		}
		// Log unused data
		if (databufcount != 0) {
			if (logit)
			{
				logerror("\t");
				for (int offs = 0; offs < databufcount; offs++)
					logerror("%08X ", databuffer[offs]);
				logerror("-- Unused data\n");
			}
		}
	}
}

// the color key tests the tap nearest the sample, and other keyed taps are filled from the first tap
// if the first is keyed too, texmode bit 4 clear fills them from the nearest; guess
static inline bool zeus_apply_color_key(uint8_t &t0, uint8_t &t1, uint8_t &t2, uint8_t &t3,
	int32_t curu, int32_t curv, uint16_t transcolor, bool shade)
{
	const bool ur = (curu & 0xff) >= 0x80, vr = (curv & 0xff) >= 0x80;
	const uint8_t nearest = vr ? (ur ? t3 : t2) : (ur ? t1 : t0);
	if (nearest == transcolor)
		return false;
	const uint8_t fill = (shade || t0 != transcolor) ? t0 : nearest;
	if (t0 == transcolor) t0 = fill;
	if (t1 == transcolor) t1 = fill;
	if (t2 == transcolor) t2 = fill;
	if (t3 == transcolor) t3 = fill;
	return true;
}

// reg 0x66 holds the exponent of the vertex scale, 0x8e for unity
float zeus2_renderer::zeus2_vertex_scale() const
{
	return std::ldexp(1.0f, int(m_state->m_zeusbase[0x66] - 0x8e));
}

// reg 0x68 holds the exponent of the u and v scale, 0x9d for unity
float zeus2_renderer::zeus2_uv_scale() const
{
	return std::ldexp(1.0f, int(m_state->m_zeusbase[0x68] - 0x9d));
}

// Apply the reg 0x66 scale and the model matrix; fScale is passed so the quad path computes it once.
void zeus2_renderer::zeus2_transform_vertex(vertex_t &vert, float fScale, uint32_t texdata, int logit)
{
	float x = vert.x * fScale, y = vert.y * fScale, z = vert.p[0] * fScale;
#if PRINT_TEX_INFO
	if (logit)
		m_state->check_tex(texdata, z, m_state->zeus_matrix[2][2], m_state->zeus_trans[2]);
#endif
	vert.x    = x * m_state->zeus_matrix[0][0] + y * m_state->zeus_matrix[0][1] + z * m_state->zeus_matrix[0][2] + m_state->zeus_trans[0];
	vert.y    = x * m_state->zeus_matrix[1][0] + y * m_state->zeus_matrix[1][1] + z * m_state->zeus_matrix[1][2] + m_state->zeus_trans[1];
	vert.p[0] = x * m_state->zeus_matrix[2][0] + y * m_state->zeus_matrix[2][1] + z * m_state->zeus_matrix[2][2] + m_state->zeus_trans[2];
}

/*************************************
 *  Draw a quad
 *************************************/
void zeus2_renderer::zeus2_draw_quad(const uint32_t *databuffer, uint32_t texdata, int logit)
{
	vertex_t vert[4];

	if (logit) {
		m_state->logerror("quad %d", m_state->zeus_quad_size);
#if PRINT_TEX_INFO
		m_state->logerror(" %s\n", m_state->tex_info());
#else
		m_state->logerror("\n");
#endif
	}
	// PZr = (PZ * M22) + (PY * M21) + (PX * M20) + 0
	// AZp = (AZ * M22) + (AY * M21) + (AX * M20) + TZ
	// AYp = (AZ * M12) + (AY * M11) + (AX * M10) + TY
	// AXp = (AZ * M02) + (AY * M01) + (AX * M00) + TX

	/* extract raw x,y,z */
	if (m_state->m_atlantis) {
		// Atlantis quad 14
		texdata = databuffer[1];
		vert[0].x = (int16_t)databuffer[2];
		vert[0].y = (int16_t)databuffer[3];
		vert[0].p[0] = (int16_t)databuffer[4];
		vert[0].p[1] = ((databuffer[5] >> 0) & 0xff);
		vert[0].p[2] = ((databuffer[5] >> 8) & 0xff);

		vert[1].x = (int16_t)(databuffer[2] >> 16);
		vert[1].y = (int16_t)(databuffer[3] >> 16);
		vert[1].p[0] = (int16_t)(databuffer[4] >> 16);
		vert[1].p[1] = ((databuffer[5] >> 16) & 0xff);
		vert[1].p[2] = ((databuffer[5] >> 24) & 0xff);

		vert[2].x = (int16_t)databuffer[6];
		vert[2].y = (int16_t)databuffer[7];
		vert[2].p[0] = (int16_t)databuffer[8];
		vert[2].p[1] = ((databuffer[9] >> 0) & 0xff);
		vert[2].p[2] = ((databuffer[9] >> 8) & 0xff);

		vert[3].x = (int16_t)(databuffer[6] >> 16);
		vert[3].y = (int16_t)(databuffer[7] >> 16);
		vert[3].p[0] = (int16_t)(databuffer[8] >> 16);
		vert[3].p[1] = ((databuffer[9] >> 16) & 0xff);
		vert[3].p[2] = ((databuffer[9] >> 24) & 0xff);

		// the microcode's float() has no zero case, so a u or v of 0 converts to 0.5
		for (auto &v : vert)
		{
			if (v.p[1] == 0.0f)
				v.p[1] = 0.5f;
			if (v.p[2] == 0.0f)
				v.p[2] = 0.5f;
		}
	}
	else {
		vert[0].x = (int16_t)databuffer[2];
		vert[0].y = (int16_t)databuffer[3];
		vert[0].p[0] = (int16_t)databuffer[6];
		vert[0].p[1] = (databuffer[1] >> 0) & 0x3ff;
		vert[0].p[2] = (databuffer[1] >> 16) & 0x3ff;

		vert[1].x = (int16_t)(databuffer[2] >> 16);
		vert[1].y = (int16_t)(databuffer[3] >> 16);
		vert[1].p[0] = (int16_t)(databuffer[6] >> 16);
		vert[1].p[1] = (databuffer[4] >> 0) & 0x3ff;
		vert[1].p[2] = (databuffer[4] >> 10) & 0x3ff;

		vert[2].x = (int16_t)databuffer[8];
		vert[2].y = (int16_t)databuffer[9];
		vert[2].p[0] = (int16_t)databuffer[7];
		vert[2].p[1] = (databuffer[4] >> 20) & 0x3ff;
		vert[2].p[2] = (databuffer[5] >> 0) & 0x3ff;

		vert[3].x = (int16_t)(databuffer[8] >> 16);
		vert[3].y = (int16_t)(databuffer[9] >> 16);
		vert[3].p[0] = (int16_t)(databuffer[7] >> 16);
		vert[3].p[1] = (databuffer[5] >> 10) & 0x3ff;
		vert[3].p[2] = (databuffer[5] >> 20) & 0x3ff;
	}

	float const fScale = zeus2_vertex_scale();
	float const uvScale = zeus2_uv_scale();
	for (int i = 0; i < 4; i++)
	{
		zeus2_transform_vertex(vert[i], fScale, texdata, logit && i == 0);

		vert[i].p[1] *= uvScale;
		vert[i].p[2] *= uvScale;
		vert[i].p[2] += int16_t(texdata >> 16);
		vert[i].p[1] *= 256.0f;
		vert[i].p[2] *= 256.0f;
		vert[i].p[3] = 256.0f;      // unity

		if (LOG_VERTEX && logit)
		{
			m_state->logerror("\t\t(%f,%f,%f) (%02X,%02X)\n",
				vert[i].x, vert[i].y, vert[i].p[0],
				int(vert[i].p[1] / 256.0f), int(vert[i].p[2] / 256.0f));
		}
	}
	// quads are unlit with the pixel ALU off
	bool const lit = BIT(m_state->m_renderRegs[0x40], 17);
	// quad size 14 holds vertex normals, two of 3x10 signed bits interleaved in each 64-bit word
	if (lit && m_state->zeus_quad_size == 14)
	{
		for (int i = 0; i < 4; i++)
		{
			uint32_t const lo = databuffer[10 + (i & 2)], hi = databuffer[11 + (i & 2)];
			vert[i].p[3] = zeus2_light_intensity(
				(i & 1) ? util::sext(lo >> 10, 10) : util::sext(lo, 10),
				(i & 1) ? util::sext(hi, 10)       : util::sext(lo >> 20, 10),
				(i & 1) ? util::sext(hi >> 20, 10) : util::sext(hi >> 10, 10));
		}
	}
	// quad size 12 holds baked light, 10 bits per vertex at full scale 512
	if (lit && m_state->zeus_quad_size == 12)
	{
		for (int i = 0; i < 4; i++)
		{
			uint32_t const v = (databuffer[10 + (i >> 1)] >> ((i & 1) ? 16 : 0)) & 0x3ff;
			float fade = 1.0f;
			if (m_state->m_ucodeTraits.fade_light_by_z)
				fade = std::max((m_state->zeus_light[1] - (std::max(vert[i].p[0], 0.0f) + 0.5f)) * m_state->zeus_light[2], 0.0f);
			else if (m_state->m_ucodeTraits.scale_light)
				fade = m_state->zeus_light[2];
			vert[i].p[3] = float(v) * 256.0f / zeus2_light_unity() * fade;
		}
	}
	zeus2_render_poly(vert, 4, texdata, logit);
}

// reg 0x40 bit 10 doubles the light; guess
float zeus2_renderer::zeus2_light_unity() const
{
	return BIT(m_state->m_renderRegs[0x40], 10) ? 256.0f : 512.0f;
}

float zeus2_renderer::zeus2_light_intensity(float nx, float ny, float nz)
{
	if (!m_state->m_lightTableSize)
		return 256.0f;

	float const *lv = m_state->zeus_light;
	float const vx = nx * m_state->zeus_matrix[0][0] + ny * m_state->zeus_matrix[0][1] + nz * m_state->zeus_matrix[0][2];
	float const vy = nx * m_state->zeus_matrix[1][0] + ny * m_state->zeus_matrix[1][1] + nz * m_state->zeus_matrix[1][2];
	float const vz = nx * m_state->zeus_matrix[2][0] + ny * m_state->zeus_matrix[2][1] + nz * m_state->zeus_matrix[2][2];
	float const dot = vx * lv[0] + vy * lv[1] + vz * lv[2];

	// reg 0x66 scales the normal as it does a vertex; a dot of 512 is full scale, and a larger one wraps
	int const idx = int(std::floor(dot * zeus2_vertex_scale() / 8.0f)) & 0x7f;
	bool const packed = m_state->m_lightTableSize != 0x80;
	uint32_t ent = m_state->m_lightTable[(m_state->m_lightTableBase + (packed ? (idx >> 1) : idx)) & 0x7f];
	if (packed)     // two entries per word, the high halves of the floats
		ent = BIT(idx, 0) ? (ent & 0xffff0000) : (ent << 16);
	return std::bit_cast<float>(ent) * 256.0f / zeus2_light_unity();
}

// thegrid's trimesh ucode pm3dli sends one vertex per 8-word record.  Commands 0xa7 and 0xaf
// differ only in which of two slots the standing vertex is saved to before the new one arrives,
// so the primitive is those two slots plus the newest; bit 0x200000 marks a full set.
void zeus2_renderer::zeus2_draw_mesh_vertex(const uint32_t *databuffer, uint32_t texdata, uint8_t cmd, int logit)
{
	vertex_t vert;

	// Each record holds the vertex twice, the second pose as a delta, and the light table gets a
	// normal for each; the interp factor from FIFO command 0xb7 blends the pair.
	float const t = m_state->m_interpFactor;
	vert.x    = (int16_t)(databuffer[2] >> 16) + t * (int16_t)(databuffer[4] >> 16);
	vert.y    = (int16_t)databuffer[3]         + t * (int16_t)databuffer[5];
	vert.p[0] = (int16_t)(databuffer[3] >> 16) + t * (int16_t)(databuffer[5] >> 16);

	float const na = zeus2_light_intensity(util::sext(databuffer[6], 10), util::sext(databuffer[6] >> 20, 10), util::sext(databuffer[7] >> 10, 10));
	float const nb = zeus2_light_intensity(util::sext(databuffer[6] >> 10, 10), util::sext(databuffer[7], 10), util::sext(databuffer[7] >> 20, 10));
	vert.p[3] = BIT(m_state->m_renderRegs[0x40], 17) ? na + t * (nb - na) : 256.0f;

	// u and v are already 8.8 texels here, so the reg 0x68 scale the quad fields need does not apply
	vert.p[1] = float(databuffer[1] & 0xffff);
	vert.p[2] = float(databuffer[1] >> 16) + float(int16_t(texdata >> 16)) * 256.0f;

	zeus2_transform_vertex(vert, zeus2_vertex_scale(), texdata, logit);

	if (cmd == 0xa7)
		m_meshvert[0] = m_meshvert[2];
	else if (cmd == 0xaf)
		m_meshvert[1] = m_meshvert[2];
	m_meshvert[2] = vert;

	if (databuffer[0] & 0x00200000)
	{
		vertex_t tri[3] = { m_meshvert[0], m_meshvert[1], m_meshvert[2] };
		zeus2_render_poly(tri, 3, texdata, logit);
	}
}

// crusnexo's car shadows: a whole quad in one FIFO command
void zeus2_renderer::zeus2_draw_direct_quad(const uint32_t *databuffer, int logit)
{
	static constexpr int XW[4] = { 1, 1, 9, 9 };
	static constexpr int YW[4] = { 3, 3, 10, 10 };
	static constexpr int ZW[4] = { 5, 5, 11, 11 };
	static constexpr int UVW[4] = { 2, 4, 6, 7 };
	uint32_t const texdata = databuffer[8];
	float const fScale = zeus2_vertex_scale();
	float const uvScale = zeus2_uv_scale();
	vertex_t vert[4];

	for (int i = 0; i < 4; i++)
	{
		int const sh = (i & 1) ? 16 : 0;
		vert[i].x    = int16_t(databuffer[XW[i]] >> sh);
		vert[i].y    = int16_t(databuffer[YW[i]] >> sh);
		vert[i].p[0] = int16_t(databuffer[ZW[i]] >> sh);
		zeus2_transform_vertex(vert[i], fScale, texdata, logit && i == 0);
		vert[i].p[1] = float(databuffer[UVW[i]] & 0x3ff) * uvScale * 256.0f;
		vert[i].p[2] = (float((databuffer[UVW[i]] >> 16) & 0x3ff) * uvScale + float(int16_t(texdata >> 16))) * 256.0f;
		vert[i].p[3] = 256.0f;
	}
	zeus2_render_poly(vert, 4, texdata, logit);
}

static void zeus2_crossings(const zeus2_poly_extra_data &object, float y, zeus2_crossing &left, zeus2_crossing &right)
{
	left = right = zeus2_crossing{};
	left.x = std::numeric_limits<float>::max();
	right.x = -left.x;
	for (int i = 0; i < object.numedges; i++)
	{
		const zeus2_edge &e = object.edge[i];
		if (y < e.ytop || y > e.ybot)
			continue;
		// the last row of an edge takes the lower vertex, where the next edge starts
		const float dy = y - e.ytop;
		const zeus2_crossing p = (y == e.ybot) ? e.bottom : zeus2_crossing{
				e.top.x + dy * e.step.x, e.top.u + dy * e.step.u, e.top.v + dy * e.step.v,
				e.top.z + dy * e.step.z, e.top.l + dy * e.step.l };
		if (p.x < left.x)
			left = p;
		if (p.x > right.x)
			right = p;
	}
}

void zeus2_renderer::zeus2_render_poly(vertex_t *vert, int numverts, uint32_t texdata, int logit)
{
	// a polygon is dropped when all of it is nearer than reg 0x78, and is not clipped otherwise
	float const nearz = reinterpret_cast<float&>(m_state->m_zeusbase[0x78]);
	if (std::all_of(vert, vert + numverts, [nearz] (const vertex_t &v) { return v.p[0] < nearz; }))
		return;

	float xOrigin = reinterpret_cast<float&>(m_state->m_zeusbase[0x6a]);
	float yOrigin = reinterpret_cast<float&>(m_state->m_zeusbase[0x6b]);

	// each game's microcode holds the constant it adds to z before the reciprocal
	float zRound = (m_state->m_system == m_state->CRUSNEXO) ? 2.0f : 0.5f;

	const zeus2_device::ucode_traits &traits = m_state->m_ucodeTraits;
	float const zOffset = traits.depth_offset ? m_state->zeus_light[2] : 0.0f;

	float const oozBase = 1U << (m_state->m_zeusbase[0x6c] & 0x1f);
	for (int i = 0; i < numverts; i++)
	{
		// a vertex behind the eye is projected from z 0
		vert[i].p[0] = std::max(vert[i].p[0], 0.0f);

		float ooz = oozBase / (vert[i].p[0] + zRound);

		vert[i].x *= ooz;
		vert[i].y *= ooz;
		vert[i].x += xOrigin;
		vert[i].y += yOrigin;
		if (traits.limit_y)
			vert[i].y = std::max(vert[i].y, -50.0f);
		// depth is eye z in 12.16; depth, u and v are linear in screen space
		float const depth = traits.far_depth ? 4095.9375f : (vert[i].p[0] + zOffset);
		vert[i].p[0] = float(0x1000 << zeus2_device::DEPTH_EXTRA_BITS) * depth;

		if (LOG_VERTEX && logit)
			m_state->logerror("\t\t\tTranslated=(%f,%f, %f) scale = %f\n", vert[i].x, vert[i].y, vert[i].p[0], ooz);
	}
	// cull back faces by their projected winding
	float const slowHSR = ((vert[0].y - vert[1].y) * (vert[1].x - vert[2].x) - (vert[0].x - vert[1].x) * (vert[1].y - vert[2].y));
	if (slowHSR >= 0)
		return;

	// a vertex y is a whole row limited to 16 bits, its x keeps the fraction; the limit is a guess
	float slopey[4];
	for (int i = 0; i < numverts; i++)
	{
		float const row = std::clamp(std::floor(vert[i].y), -32768.0f, 32767.0f);
		slopey[i] = traits.exact_slopes ? vert[i].y : row;
		vert[i].y = row;
	}
	const auto [top, bottom] = std::minmax_element(vert, vert + numverts, [] (const vertex_t &a, const vertex_t &b) { return a.y < b.y; });
	const rectangle &clip = m_state->zeus_cliprect;
	// tested as floats, since a row can be NaN
	if (top->y == bottom->y || !(top->y <= clip.bottom() && bottom->y >= clip.top()))
		return;
	const int ystart = int(std::max(top->y, float(clip.top())));
	const int ystop = int(std::min(bottom->y, float(clip.bottom())));

	zeus2_poly_extra_data& extra = this->object_data().next();

	// texmode bit 6 clear selects point sampling; guess
	extra.point_sample = !(texdata & 0x40);
	extra.frame_base = m_state->frame_addr_from_xy(0, 0, true);
	extra.frame_shift = m_state->frame_row_shift();
	int texmode = texdata & 0xffff;
	extra.texwidth = 0x20 << ((texmode >> 2) & 3);
	extra.solidcolor = m_state->m_renderRegs[0x06] & 0x7fff;
	// texmode bit 11 takes the color from the solid fill, and bit 10 then ignores the texture's shape
	// TODO: bit 11 alone is not applied to direct-color and embedded-alpha textures
	extra.solid_color_enable = BIT(texmode, 11);
	extra.solid_enable = ((texmode & 0x0c00) == 0x0c00);

	extra.transcolor = (texmode & 0x180) ? 0 : 0x100;
	extra.key_shade = (texmode & 0x10) != 0;
	extra.texbase = m_state->WAVERAM_BLOCK0(m_state->zeus_texbase);
	extra.palbase = m_palettes.last().data();
	// reg 0x15 is a tolerance added to the depth for the compare, in 13.11; the scale is a guess
	extra.depth_bias = util::sext(m_state->m_renderRegs[0x15], 24) * (2 << zeus2_device::DEPTH_EXTRA_BITS);
	// reg 0x14 bit 5 disables the depth test and bit 6 depth writes
	extra.depth_test_enable = !(m_state->m_renderRegs[0x14] & 0x000020);
	extra.depth_write_enable = !(m_state->m_renderRegs[0x14] & 0x000040);
	extra.depth_at_center = BIT(m_state->m_renderRegs[0x14], 14);
	// reg 0x40 bit 17 turns the pixel ALU on
	// bits 8-15 pick the destination factor, 0x02 for reg 0x0d
	extra.blend_enable = (m_state->m_renderRegs[0x40] & 0x02ff00) == 0x020200;
	// bits 0-7 pick what scales the texel, 0x02 for reg 0x0c and 0x04 for the light
	// regs 0x0c and 0x0d are 1.8 fixed point, clamped to 0x100 for scale8()
	extra.srcAlpha = ((m_state->m_renderRegs[0x40] & 0xff) == 0x04) ? 0x100 : std::min<uint32_t>(m_state->m_renderRegs[0x0c], 0x100);
	extra.dstAlpha = std::min<uint32_t>(m_state->m_renderRegs[0x0d], 0x100);
	// reg 0x40 bit 23 mixes in the object color, through regs 0x44 and 0x48; guess
	extra.object_color_enable = BIT(m_state->m_renderRegs[0x40], 23);
	// without it, bits 8-15 at 0x44 add the object color times the light
	extra.object_color_add = (m_state->m_renderRegs[0x40] & 0x82ff00) == 0x024400;
	extra.object_color = m_state->m_renderRegs[0x0b] & 0xffffff;
	extra.texture_alpha = false;
	extra.texture_rgb555 = false;
	render_delegate callback(&zeus2_renderer::render_poly_8bit<zeus2_device::get_texel_8bit_4x2>, this);
	switch (texmode & 0x3)
	{
	case 0:
		callback = render_delegate(&zeus2_renderer::render_poly_8bit<zeus2_device::get_texel_4bit_2x2>, this);
		extra.texwidth >>= 1;
		break;
	case 1:
		break;
	case 2:
		// bit 7 selects a texture with embedded alpha; guess
		if (texmode & 0x80)
		{
			callback = render_delegate(&zeus2_renderer::render_poly_8bit<zeus2_device::get_texel_8bit_2x2_alpha>, this);
			extra.texture_alpha = true;
		}
		else
		{
			extra.texture_rgb555 = true;
		}
		break;
	default:
		m_state->logerror("unknown texel type");
		callback = render_delegate(&zeus2_renderer::render_poly_8bit<zeus2_device::get_texel_8bit_2x2>, this);
		break;
	}

	// reg 0x0c takes the place of the light
	if (extra.blend_enable && (m_state->m_renderRegs[0x40] & 0xff) == 0x02)
	{
		for (int i = 0; i < numverts; i++)
			vert[i].p[3] = 256.0f;
	}

	extra.numedges = 0;
	for (int i = 0; i < numverts; i++)
	{
		const int ia = i, ib = (i + 1 == numverts) ? 0 : i + 1;
		const int i0 = (vert[ia].y <= vert[ib].y) ? ia : ib;
		const int i1 = (i0 == ia) ? ib : ia;
		if (vert[i0].y == vert[i1].y)
			continue;
		const vertex_t &v0 = vert[i0];
		const vertex_t &v1 = vert[i1];
		zeus2_edge &e = extra.edge[extra.numedges++];
		float const oody = 1.0f / std::max(slopey[i1] - slopey[i0], 1.0f);
		e.ytop = v0.y;
		e.ybot = v1.y;
		e.top = { v0.x, v0.p[1], v0.p[2], v0.p[0], v0.p[3] };
		e.bottom = { v1.x, v1.p[1], v1.p[2], v1.p[0], v1.p[3] };
		e.step = { (v1.x - v0.x) * oody, (v1.p[1] - v0.p[1]) * oody, (v1.p[2] - v0.p[2]) * oody,
				(v1.p[0] - v0.p[0]) * oody, (v1.p[3] - v0.p[3]) * oody };
	}

	// a row draws every pixel its span touches, top and bottom rows included
	if (m_extents.size() < size_t(ystop - ystart + 1))
		m_extents.resize(ystop - ystart + 1);
	for (int y = ystart; y <= ystop; y++)
	{
		extent_t &ext = m_extents[y - ystart];
		zeus2_crossing l, r;
		ext.startx = ext.stopx = 0;
		ext.userdata = nullptr;
		zeus2_crossings(extra, float(y), l, r);
		if (l.x <= r.x && l.x < clip.right() + 1 && r.x >= clip.left())
		{
			ext.startx = int16_t(std::max(std::floor(l.x), float(clip.left())));
			ext.stopx = int16_t(std::min(std::floor(r.x), float(clip.right())) + 1);
		}
	}
	render_extents<0>(clip, callback, ystart, ystop - ystart + 1, &m_extents[0]);
}



/*************************************
*  Rasterizers
*************************************/

// texel * light + mix(texel, object, light) * light; guess
// light has 0x200 as unity here, as the mode also sets reg 0x40 bit 10
static inline rgb_t ATTR_FORCE_INLINE zeus2_mix_object_color(rgb_t texel, rgb_t object, int32_t light)
{
	auto const mix =
			[light] (int32_t t, int32_t o)
			{
				return uint8_t(std::clamp((t * light * (0x400 - light) + o * light * light) >> 18, 0, 255));
			};
	return rgb_t(mix(texel.r(), object.r()), mix(texel.g(), object.g()), mix(texel.b(), object.b()));
}

// (texel + object) * light
static inline rgb_t ATTR_FORCE_INLINE zeus2_add_object_color(rgb_t texel, rgb_t object, int32_t light)
{
	auto const add =
			[light] (int32_t t, int32_t o)
			{
				return uint8_t(std::clamp(((t + o) * light) >> 8, 0, 255));
			};
	return rgb_t(add(texel.r(), object.r()), add(texel.g(), object.g()), add(texel.b(), object.b()));
}

// blend srcColor into a pixel and update its depth
static inline void ATTR_FORCE_INLINE zeus2_write_pixel(uint32_t &colorpix, int32_t &depthpix, rgb_t srcColor,
	int32_t intensity, bool blend_enable, int32_t srcAlpha, int32_t dstAlpha, bool depth_write_enable, int32_t depthVal)
{
	// the light can exceed unity, so saturate per channel
	if (intensity != 0x100)
	{
		srcColor = rgb_t(std::clamp((srcColor.r() * intensity) >> 8, 0, 255),
			std::clamp((srcColor.g() * intensity) >> 8, 0, 255),
			std::clamp((srcColor.b() * intensity) >> 8, 0, 255));
	}
	if (blend_enable) {
		// If src alpha is 0 don't write
		if (srcAlpha == 0x00)
			return;
		rgb_t dstColor = colorpix;
		if (srcAlpha != 0x100)
			srcColor.scale8(srcAlpha);
		if (dstAlpha == 0x100)
			srcColor += dstColor;
		else
			srcColor += dstColor.scale8(dstAlpha);
	}
	colorpix = srcColor;
	if (depth_write_enable)
		depthpix = depthVal;
}

template <uint8_t (*GetTexel)(zeus2_device &, const uint32_t *, int, int, int)>
void zeus2_renderer::render_poly_8bit(int32_t scanline, const extent_t &extent, const zeus2_poly_extra_data& object, int threadid)
{
	const uint32_t *texbase = object.texbase;
	uint16_t transcolor = object.transcolor;
	const bool keyed = (transcolor != 0x100);   // 0x100 matches no texel
	int32_t srcAlpha = object.srcAlpha;
	int32_t dstAlpha = object.dstAlpha;
	bool depth_write_enable = object.depth_write_enable;
	int texwidth = object.texwidth;
	// RGB555 solidcolor expanded to RGB32
	uint32_t solidColor = ((object.solidcolor & 0x7c00) << 9) | ((object.solidcolor & 0x3e0) << 6) | ((object.solidcolor & 0x1f) << 3);
	int x;

	uint32_t addr = object.frame_base + (scanline << object.frame_shift);
	int32_t *depthptr = &m_state->m_frameDepth[addr];
	uint32_t *colorptr = &m_state->m_frameColor[addr];

	if (extent.startx >= extent.stopx)
		return;
	zeus2_crossing l, r;
	zeus2_crossings(object, float(scanline), l, r);
	// the left edge's values land on the first pixel; the step along the row is at most 1/2
	const double first = std::floor(l.x);
	const double step = 1.0 / std::max(std::floor(r.x) - first, 2.0);
	// reg 0x14 bit 14 corrects depth for the edge's fraction of a pixel; guess
	const double zfirst = object.depth_at_center ? l.x - 0.5 : first;
	// texel n is centered on n + 0.5, so the filter starts half a texel (0x80 in 8.8) back
	const float half = object.point_sample ? 0.0f : 128.0f;

	for (x = extent.startx; x < extent.stopx; x++)
	{
		const double t = (x - first) * step;
		const double z = l.z + (x - zfirst) * step * (double(r.z) - l.z);
		const float curu_f = float(l.u + t * (double(r.u) - l.u)) - half;
		const float curv_f = float(l.v + t * (double(r.v) - l.v)) - half;
		// light with 8 extra fraction bits
		const int32_t curi = int32_t((l.l + t * (double(r.l) - l.l)) * 256.0);
		const int32_t curz = int32_t(std::clamp(z, -1e9, 1e9));
		const int32_t curu = int32_t(curu_f);
		const int32_t curv = int32_t(curv_f);

		// depth has 12 integer bits and wraps, so a negative one lands at the far end
		const int32_t curDepthVal = curz & ((0x1000000 << zeus2_device::DEPTH_EXTRA_BITS) - 1);
		if (!object.depth_test_enable || std::max(curDepthVal + object.depth_bias, 0) <= depthptr[x])
		{
			int u0 = (curu >> 8);
			const int v0 = (curv >> 8);
			if (u0 < 0) u0 = 0;
			const int u1 = object.point_sample ? u0 : u0 + 1;
			const int v1 = object.point_sample ? v0 : v0 + 1;
			rgb_t srcColor = solidColor;
			bool draw = false;
			if (object.solid_enable)
			{
				draw = true;
			}
			else if (object.texture_rgb555)
			{
				// a keyed direct-color texture leaves texel 0x0000 transparent; guess
				srcColor = m_state->get_rgb555(*m_state, texbase, v0, u0, texwidth);
				if (!keyed || (uint32_t(srcColor) & 0xffffff) != 0)
					colorptr[x] = srcColor;
			}
			else if (object.texture_alpha)
			{
				// Rendering for textures with embedded alpha
				uint8_t texel0 = GetTexel(*m_state, texbase, v0, u0, texwidth);
				uint8_t texel1 = GetTexel(*m_state, texbase, v0, u1, texwidth);
				uint8_t texel2 = GetTexel(*m_state, texbase, v1, u0, texwidth);
				uint8_t texel3 = GetTexel(*m_state, texbase, v1, u1, texwidth);
				uint8_t alpha0 = zeus2_device::get_alpha_8bit_2x2_alpha(*m_state, texbase, v0, u0, texwidth);
				uint8_t alpha1 = zeus2_device::get_alpha_8bit_2x2_alpha(*m_state, texbase, v0, u1, texwidth);
				uint8_t alpha2 = zeus2_device::get_alpha_8bit_2x2_alpha(*m_state, texbase, v1, u0, texwidth);
				uint8_t alpha3 = zeus2_device::get_alpha_8bit_2x2_alpha(*m_state, texbase, v1, u1, texwidth);
				uint32_t uFactor = curu & 0xff;
				uint32_t vFactor = curv & 0xff;
				srcAlpha = ((alpha0 * (256 - uFactor) + alpha1 * (uFactor)) * (256 - vFactor) + (alpha2 * (256 - uFactor) + alpha3 * (uFactor)) * (vFactor)) >> 16;
				if (srcAlpha != 0)
				{
					uint32_t color0 = object.palbase[texel0];
					uint32_t color1 = object.palbase[texel1];
					uint32_t color2 = object.palbase[texel2];
					uint32_t color3 = object.palbase[texel3];
					rgb_t filtered = rgbaint_t::bilinear_filter(color0, color1, color2, color3, curu, curv);
					rgb_t dstColor = colorptr[x];
					dstAlpha = 0x100 - srcAlpha;
					filtered.scale8(srcAlpha);
					filtered += dstColor.scale8(dstAlpha);
					colorptr[x] = filtered;
				}
				// a transparent texel still writes its depth
				if (depth_write_enable)
					depthptr[x] = curDepthVal;
			}
			else if (object.point_sample)
			{
				const uint8_t texel = GetTexel(*m_state, texbase, v0, u0, texwidth);
				draw = !keyed || texel != transcolor;
				srcColor = object.palbase[texel];
			}
			else
			{
				uint8_t texel0 = GetTexel(*m_state, texbase, v0, u0, texwidth);
				uint8_t texel1 = GetTexel(*m_state, texbase, v0, u1, texwidth);
				uint8_t texel2 = GetTexel(*m_state, texbase, v1, u0, texwidth);
				uint8_t texel3 = GetTexel(*m_state, texbase, v1, u1, texwidth);
				if (!keyed || zeus_apply_color_key(texel0, texel1, texel2, texel3, curu, curv, transcolor, object.key_shade))
				{
					uint32_t color0 = object.palbase[texel0];
					uint32_t color1 = object.palbase[texel1];
					uint32_t color2 = object.palbase[texel2];
					uint32_t color3 = object.palbase[texel3];
					srcColor = rgbaint_t::bilinear_filter(color0, color1, color2, color3, curu, curv);
					draw = true;
				}
			}
			if (object.solid_color_enable)
				srcColor = solidColor;
			if (draw)
			{
				int32_t intensity = (curi + 0x80) >> 8;
				if (object.object_color_enable)
				{
					srcColor = zeus2_mix_object_color(srcColor, object.object_color, intensity);
					intensity = 0x100;
				}
				else if (object.object_color_add)
				{
					srcColor = zeus2_add_object_color(srcColor, object.object_color, intensity);
					intensity = 0x100;
				}
				zeus2_write_pixel(colorptr[x], depthptr[x], srcColor, intensity, object.blend_enable,
					srcAlpha, dstAlpha, depth_write_enable, curDepthVal);
			}
		}
	}
}

/*************************************
 *  Debugging tools
 *************************************/

void zeus2_device::log_fifo_command(const uint32_t *data, int numwords, const char *suffix)
{
	int wordnum;
	logerror("Zeus cmd %02X :", data[0] >> 24);
	for (wordnum = 0; wordnum < numwords; wordnum++)
		logerror(" %08X", data[wordnum]);
	logerror("%s", suffix);
}

#if PRINT_TEX_INFO
#include <iomanip>

void zeus2_device::check_tex(uint32_t &texmode, float &zObj, float &zMat, float &zOff)
{
	if (tex_map.count(zeus_texbase) == 0) {
		std::string infoStr;
		std::stringstream infoStream;
		infoStream << "tex=0x" << std::setw(8) << std::setfill('0') << std::hex << zeus_texbase << " ";
		infoStream << "pal=0x" << std::setw(8) << std::setfill('0') << m_curPalTableSrc << " ";
		infoStream << "texdata=" << std::setw(8) << std::hex << texmode << " ";
		infoStream << "68(uvFloat)=" << std::setw(2) << std::hex << m_zeusbase[0x68] << " ";
		infoStream << "(6c)=" << m_zeusbase[0x6c] << " ";
		infoStream << "(63)=" << std::setw(6) << std::dec << reinterpret_cast<float&>(m_zeusbase[0x63]) << " ";
		infoStream << "zOff=" << std::setw(6) << std::dec << zOff << " ";
		infoStream << "R40=" << std::setw(6) << std::hex << m_renderRegs[0x40] << " ";
		infoStream << "R14=" << m_renderRegs[0x14] << " ";
		infoStream << "R15=" << m_renderRegs[0x15] << " ";
		infoStream << "R0B(LC)=" << std::setw(6) << m_renderRegs[0x0b] << " ";
		infoStream << "R0C(FGD)=" << std::setw(3) << m_renderRegs[0x0c] << " ";
		infoStream << "R0D(BGD)=" << std::setw(3) << m_renderRegs[0x0d] << " ";
		infoStr += infoStream.str();
		infoStr += tex_info();

		tex_map.insert(std::pair<uint32_t, std::string>(zeus_texbase, infoStr));
		osd_printf_info("%s\n", infoStr);
	}
}

std::string zeus2_device::tex_info(void)
{
	std::string retVal;
	if (m_system == CRUSNEXO) {
		switch (zeus_texbase) {
		// crusnexo
		case 0x01fc00:      retVal = "credits / insert coin"; break;
		case 0x1dc000:      retVal = "copywrite text"; break;
		case 0x0e7400:      retVal = "tire"; break;
		case 0x0e8800:      retVal = "star behind tire"; break;
		case 0x0e6800:      retVal = "crusn exotica text"; break;
		case 0x02a400:      retVal = "Yellow Letters / Numbers"; break;
		case 0x1fd000:      retVal = "Star burst in license plate screen"; break;
		case 0x1e9800:      retVal = "Red Letter in license plate screen"; break;
		case 0x0c1c00:      retVal = "Car parts"; break;
		case 0x0006f000:    retVal = "license plate background"; break;
		case 0x0006f400:    retVal = "blue on white license plate names"; break;
		case 0x00047800:    retVal = "baby body"; break;
		case 0x000e7000:    retVal = "crusn exotica yellow glow"; break;
		case 0x0002b000:    retVal = "blue crusn stencil behind leader list"; break;
		case 0x001f4800:    retVal = "number keypad"; break;
		case 0x001e7800:    retVal = "register now logo"; break;
		case 0x001e5000:    retVal = "blue start game / enter code / earn miles"; break;
		case 0x0001c800:    retVal = "black letters silver back track select / crusn"; break;
		case 0x001df400:    retVal = "first place / free race logo"; break;
		case 0x001ddc00:    retVal = "secret car logo"; break;
		case 0x0006e800:    retVal = "???"; break;
		case 0x001f1c00:    retVal = "black 0-9 on silver background"; break;
		case 0x001ec800:    retVal = "black on silver holland/amazon/sahara"; break;
		case 0x001f7800:    retVal = "license plate background white"; break;
		case 0x001f7000:    retVal = "red Hot Times writing"; break;
		case 0x001eb000:    retVal = "black numbers 0-10 on silver background"; break;
		case 0x00100800:    retVal = "sunset and stars sky background"; break;
		case 0x00108c00:    retVal = "asphalt surface"; break;
		case 0x0010c000:    retVal = "wood surface?"; break;
		case 0x0010e400:    retVal = "palm tree"; break;
		case 0x00118c00:    retVal = "highway green signs"; break;
		case 0x000f6400:    retVal = "glowing feather?"; break;
		case 0x00112c00:    retVal = "fancy street lamps"; break;
		case 0x00032400:    retVal = "lady driver body"; break;
		case 0x000b5400:    retVal = "blue firebird car"; break;
		case 0x00089c00:    retVal = "brown hummer car"; break;
		case 0x00110c00:    retVal = "oak tree"; break;
		case 0x00115400:    retVal = "welcome to las vegas sign"; break;
		case 0x000f3c00:    retVal = "star or headlight?"; break;
		case 0x00127400:    retVal = "another (lod) star or headlight?"; break;
		default: retVal = "Unknown"; break;
		}
	}
	else if (m_system == MWSKINS) {
		switch (zeus_texbase) {
		// mwskinsa
		case 0x1fdf00:      retVal = "Skins Tip Box, s=256"; break;
		case 0x07f540:      retVal = "Left main intro"; break;
		case 0x081580:      retVal = "Right main intro"; break;
		case 0x14db00:      retVal = "silver letter b, s=64"; break;
		case 0x14d880:      retVal = "letter a"; break;
		case 0x14e000:      retVal = "letter d"; break;
		case 0x0014dd80:    retVal = "silver letter c, s=64"; break;
		case 0x0014fb80:    retVal = "silver letter o, s=64"; break;
		case 0x0014ec80:    retVal = "silver letter i, s=64"; break;
		case 0x0014f900:    retVal = "silver letter n, s=64"; break;
		case 0x00150580:    retVal = "silver letter s, s=64"; break;
		case 0x00150800:    retVal = "silver letter t, s=64"; break;
		case 0x00150300:    retVal = "silver letter r, s=64"; break;
		case 0x0014e780:    retVal = "silver letter g, s=64"; break;
		case 0x00153280:    retVal = "silver letter C, s=64"; break;
		case 0x0014e280:    retVal = "silver letter e, s=64"; break;
		case 0x0014b800:    retVal = "silver letter O, s=64"; break;
		case 0x00152d80:    retVal = "silver letter A, s=64"; break;
		case 0x0014f680:    retVal = "silver letter m, s=64"; break;
		case 0x00142b40:    retVal = "Black Screen?"; break;
		case 0x00004740:    retVal = "picture bridge over water, s=256"; break;
		case 0x00005c80:    retVal = "picture water shore, s=256"; break;
		case 0x000030c0:    retVal = "left leaderboard background graphics, s=256"; break;
		case 0x00003c00:    retVal = "right leaderboard background graphics, s=256"; break;
		case 0x00040bc0:    retVal = "extreme mode, s=128, t=8alpha"; break;
		case 0x001602a0:    retVal = "photo black hat, sunglasses, gautee, s=64, t=8"; break;
		case 0x00091630:    retVal = "photo wild eye guy, s=64"; break;
		case 0x00159d80:    retVal = "white M s=32, t=4"; break;
		case 0x0015a080:    retVal = "white 9 s=32, t=4"; break;
		case 0x00159f00:    retVal = "white P s=32, t=4"; break;
		case 0x00145a40:    retVal = "white crossbar? s=32, t=4"; break;
		case 0x00145c40:    retVal = "white crossbar2? s=32, t=4"; break;
		case 0x00159300:    retVal = "white _ s=32, t=4"; break;
		case 0x00158d00:    retVal = "white 1 s=32, t=4"; break;
		case 0x00158e80:    retVal = "white 4 s=32, t=4"; break;
		case 0x0001c080:    retVal = "scorecard background, s=256, t=8alpha"; break;
		default: retVal = "Unknown"; break;
		}
	}
	else {
		switch (zeus_texbase) {
		// thegrid
		case 0x000116c8:    retVal = "letter L, s=16, t=4a"; break;
		case 0x00011668:    retVal = "letter O, s=16, t=4a"; break;
		case 0x00011828:    retVal = "letter A, s=16, t=4a"; break;
		case 0x000117c8:    retVal = "letter D, s=16, t=4a"; break;
		case 0x00011728:    retVal = "letter I, s=16, t=4a"; break;
		case 0x00011688:    retVal = "letter N, s=16, t=4a"; break;
		case 0x00011768:    retVal = "letter G, s=16, t=4a"; break;
		case 0x00155b40:    retVal = "green 1010, s=256, t=8"; break;
		case 0x0014db80:    retVal = "The Grid logo, s=256, t=8alpha"; break;
		case 0x0014f280:    retVal = "Searching fo, s=256, t=8alpha"; break;
		case 0x00150500:    retVal = "or, s=64, t=8alpha"; break;
		case 0x000c4400:    retVal = "P, s=32, t=8alpha"; break;
		case 0x000c3ba0:    retVal = "U, s=32, t=8alpha"; break;
		case 0x000c3c00:    retVal = "S, s=32, t=8alpha"; break;
		case 0x000c3c60:    retVal = "H, s=32, t=8alpha"; break;
		case 0x000c39c0:    retVal = "T, s=32, t=8alpha"; break;
		case 0x000c4c70:    retVal = "A, s=32, t=8alpha"; break;
		case 0x000c4070:    retVal = "R, s=32, t=8alpha"; break;
		case 0x000c4460:    retVal = "O, s=32, t=8alpha"; break;
		case 0x000c47a0:    retVal = "E, s=32, t=8alpha"; break;
		case 0x000c48f0:    retVal = "C, s=32, t=8alpha"; break;
		case 0x000c3de0:    retVal = "V, s=32, t=8alpha"; break;
		case 0x000c4650:    retVal = "I, s=32, t=8alpha"; break;
		case 0x000c3a20:    retVal = "N, s=32, t=8alpha"; break;
		case 0x000c4fd0:    retVal = "0, s=32, t=8alpha"; break;
		case 0x000c4290:    retVal = "., s=32, t=8alpha"; break;
		case 0x000c4f70:    retVal = "2, s=32, t=8alpha"; break;
		case 0x000c5030:    retVal = "1, s=32, t=8alpha"; break;
		case 0x000c3ec0:    retVal = "/, s=32, t=8alpha"; break;
		case 0x000c4df0:    retVal = "6, s=32, t=8alpha"; break;
		case 0x00150d00:    retVal = "System 1, s=128, t=8"; break;
		case 0x00151360:    retVal = "System 2, s=128, t=8"; break;
		case 0x001519c0:    retVal = "System 3, s=128, t=8"; break;
		case 0x00152020:    retVal = "System 4, s=128, t=8"; break;
		case 0x00152680:    retVal = "System 5, s=128, t=8"; break;
		case 0x00152ce0:    retVal = "System 6, s=128, t=8"; break;
		case 0x001509c0:    retVal = "READY!, s=128, t=8alpha"; break;
		case 0x000c2d10:    retVal = "6, s=32, t=8alpha"; break;
		case 0x000c30d0:    retVal = "0, s=32, t=8alpha"; break;
		case 0x000c2db0:    retVal = "5, s=32, t=8alpha"; break;
		case 0x000c2b30:    retVal = "9, s=32, t=8alpha"; break;
		case 0x000c2bd0:    retVal = "8, s=32, t=8alpha"; break;
		case 0x000c2c70:    retVal = "7, s=32, t=8alpha"; break;
		case 0x000c2e50:    retVal = "4, s=32, t=8alpha"; break;
		case 0x000c2ef0:    retVal = "3, s=32, t=8alpha"; break;
		case 0x000c2f90:    retVal = "2, s=32, t=8alpha"; break;
		case 0x000c3030:    retVal = "1, s=32, t=8alpha"; break;
		case 0x0014fb80:    retVal = "Brownish circle, s=64, t=8_4x2"; break;
		case 0x0014fd80:    retVal = "Midsize Dark circle rainbow edge, s=256, t=8_4x2"; break;
		case 0x00150580:    retVal = "Dark circle rainbow edge, s=256, t=8_4x2"; break;
		case 0x00012fb0:    retVal = "Red dots, s=16, t=4_2x2"; break;
		case 0x0013b500:    retVal = "Flash with purple outer edge, s=128, t=8_alpha"; break;
		case 0x001c6220:    retVal = "Yellow console?, s=128, t=8_4x2"; break;
		case 0x001c58e0:    retVal = "White/Red Fabric?, s=128, t=8_4x2"; break;
		case 0x001c8b10:    retVal = "White Fabric with yellow band LOD0?, s=64, t=8_4x2"; break;
		case 0x001c6880:    retVal = "White Fabric with yellow band LOD1?, s=128, t=8_4x2"; break;
		case 0x001c76e0:    retVal = "Chiller face, s=128, t=8_4x2"; break;
		case 0x0018cc80:    retVal = "Green grid square 10101, s=256, t=8_4x2"; break;
		case 0x00187780:    retVal = "Left logo The Grid, s=256, t=8_alpha"; break;
		case 0x0018a200:    retVal = "Right logo the Grid, s=256, t=8_alpha"; break;
		case 0x0003cc00:    retVal = "CREDITS, s=256, t=8_alpha"; break;
		case 0x0003e780:    retVal = "INSERT COINS, s=256, t=8_alpha"; break;
		case 0x0003fe00:    retVal = "White 1, s=32, t=8_alpha"; break;
		case 0x0003fbc0:    retVal = "White 2, s=64, t=8_alpha"; break;
		case 0x0003d580:    retVal = "PRESS START, s=256, t=8_alpha"; break;
		case 0x00154740:    retVal = "Just Play, s=256, t=8_4x2"; break;
		case 0x00153340:    retVal = "Enter Name, s=256, t=8_4x2"; break;
		case 0x00130d00:    retVal = "Cyrus highlight screen, s=128, t=8_4x2"; break;
		case 0x00139700:    retVal = "Green Welcome To, s=128, t=4_2x2"; break;
		case 0x0012f300:    retVal = "More people in stands, s=64, t=8_4x2"; break;
		case 0x0012fd00:    retVal = "Even more people in stands, s=64, t=8_4x2"; break;
		case 0x0003ff20:    retVal = "0, s=64, t=8_alpha"; break;
		case 0x00130300:    retVal = "People in stands, s=64, t=8_4x2"; break;
		case 0x0007c8e0:    retVal = "Greenish blob, s=64, t=8_alpha"; break;
		case 0x0015c940:    retVal = "Red +"; break;
		case 0x0015bf40:    retVal = "Blue circle with green outline"; break;
		case 0x0015c740:    retVal = "Radiation symbol"; break;
		case 0x0015cb80:    retVal = "Grey square"; break;
		case 0x0015d380:    retVal = "Green circle inside grey square"; break;
		case 0x00159f40:    retVal = "Shinny green square"; break;
		case 0x001a6340:    retVal = "Yellow ski tip"; break;
		case 0x001a65a0:    retVal = "Metal vest"; break;
		case 0x001a6a00:    retVal = "Head hole metal vest"; break;
		case 0x001a6b70:    retVal = "Yellow WES badge"; break;
		case 0x001a6140:    retVal = "Backwards Yellow WES badge"; break;
		case 0x001a6d70:    retVal = "Maybe stomach"; break;
		case 0x001a6e60:    retVal = "Maybe back"; break;
		case 0x001a6f20:    retVal = "Hand with black glove"; break;
		case 0x001a7090:    retVal = "Wes Face"; break;
		case 0x001a72c0:    retVal = "Dark red strip"; break;
		case 0x001a7340:    retVal = "Wes shoulder pad"; break;
		case 0x001a7460:    retVal = "Orange circle"; break;
		case 0x001a5e20:    retVal = "Wes belt"; break;
		case 0x001a5f40:    retVal = "Wes orange strip on side"; break;
		case 0x001a7770:    retVal = "Grey something"; break;
		case 0x001a74e0:    retVal = "Grey maybe top of boot"; break;
		case 0x001a76e0:    retVal = "Grey hexagon"; break;
		case 0x001a7800:    retVal = "Belt pouches"; break;
		case 0x0015a340:    retVal = "Green shinny block"; break;
		default: retVal = "Unknown"; break;
		}
	}
	return retVal;
}
#endif
