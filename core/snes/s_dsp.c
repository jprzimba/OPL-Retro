/*
 * S-DSP: 8 voices, BRR decoding, ADSR/GADSR envelopes, Gaussian
 * interpolation, noise, echo and mixing. Pushes 32 kHz stereo pairs into
 * g_snes.apu.ring (owned drain side: snes.c).
 *
 * The implementation follows blargg's snes_spc / SPC_DSP (the same core
 * snes9x and bsnes use), restructured to the state fields provided in
 * snes_machine.h:
 *
 *   - Per-voice sample pool: the last eight decoded BRR samples live in
 *     dsp_brr_hist[v][0..3] (older half) and dsp_out_hist[v][0..3] (newer
 *     half). dsp_pitch_cnt[v] holds the playback cursor relative to the
 *     pool start in 1/4096-sample units (0x1000 = one sample); the
 *     Gaussian window is the four consecutive samples starting at
 *     (cursor >> 12) - 1, i.e. the cursor sits between window[1] and
 *     window[2]. A new BRR group is decoded when the cursor reaches
 *     0x6000 (the pool can no longer supply window[3]); the decode shifts
 *     the pool by four and re-anchors the cursor by -0x4000, which leaves
 *     its absolute position in the sample stream unchanged.
 *   - dsp_env_state[v]: bits 0-1 = envelope phase (attack/decay/sustain/
 *     release), bits 2-4 = key-on delay counter (5 samples, matching the
 *     hardware KON delay). dsp_env_value is the 15-bit envelope level
 *     (0..32767), dsp_env_timer stores the pre-clamp level used by the
 *     obscure GAIN mode 7 ("bent increase") reference.
 *   - dsp_sample_num is the shared 30720-step rate counter (envelope and
 *     noise rates, blargg's counter table with offsets).
 *   - Echo: dsp_echo_hist[i] holds taps aged i+1 samples (FIR coefficient
 *     i multiplies tap i), dsp_echo_wpos is the word offset inside the
 *     delay line, dsp_echo_len the latched line length in words (EDL * 512).
 *     dsp_echo_timer is unused: the position is tracked by wpos/len.
 *
 * Documented approximations:
 *   - KON is applied immediately on a write to 0x4C (hardware/blargg latch
 *     it to the next of two alternating sample slots; the <=1 sample
 *     difference is inaudible). KOF is evaluated every sample.
 *   - On a BRR block with END set, the voice jumps to the loop address
 *     when LOOP is set and to the sample start otherwise (blargg always
 *     jumps to the loop address; the voice is forced into release for
 *     END-without-LOOP either way, so the difference is inaudible).
 *   - The BRR predictor history is cleared at key-on instead of retaining
 *     the previous sample's data.
 *   - FLG.7 (soft reset) forces every voice into release with envelope 0,
 *     FLG.6 mutes the output, FLG.5 disables echo writes - as hardware.
 */

#include "snes_machine.h"

#include <string.h>

/* S-DSP gaussian interpolation table (512 entries, standard ROM data). */
static const int16_t dsp_gauss[512] = {
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2,
	2, 2, 3, 3, 3, 3, 3, 4, 4, 4, 4, 4, 5, 5, 5, 5,
	6, 6, 6, 6, 7, 7, 7, 8, 8, 8, 9, 9, 9, 10, 10, 10,
	11, 11, 11, 12, 12, 13, 13, 14, 14, 15, 15, 15, 16, 16, 17, 17,
	18, 19, 19, 20, 20, 21, 21, 22, 23, 23, 24, 24, 25, 26, 27, 27,
	28, 29, 29, 30, 31, 32, 32, 33, 34, 35, 36, 36, 37, 38, 39, 40,
	41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56,
	58, 59, 60, 61, 62, 64, 65, 66, 67, 69, 70, 71, 73, 74, 76, 77,
	78, 80, 81, 83, 84, 86, 87, 89, 90, 92, 94, 95, 97, 99, 100, 102,
	104, 106, 107, 109, 111, 113, 115, 117, 118, 120, 122, 124, 126, 128, 130, 132,
	134, 137, 139, 141, 143, 145, 147, 150, 152, 154, 156, 159, 161, 163, 166, 168,
	171, 173, 175, 178, 180, 183, 186, 188, 191, 193, 196, 199, 201, 204, 207, 210,
	212, 215, 218, 221, 224, 227, 230, 233, 236, 239, 242, 245, 248, 251, 254, 257,
	260, 263, 267, 270, 273, 276, 280, 283, 286, 290, 293, 297, 300, 304, 307, 311,
	314, 318, 321, 325, 328, 332, 336, 339, 343, 347, 351, 354, 358, 362, 366, 370,
	374, 378, 381, 385, 389, 393, 397, 401, 405, 410, 414, 418, 422, 426, 430, 434,
	439, 443, 447, 451, 456, 460, 464, 469, 473, 477, 482, 486, 491, 495, 499, 504,
	508, 513, 517, 522, 527, 531, 536, 540, 545, 550, 554, 559, 563, 568, 573, 577,
	582, 587, 592, 596, 601, 606, 611, 615, 620, 625, 630, 635, 640, 644, 649, 654,
	659, 664, 669, 674, 678, 683, 688, 693, 698, 703, 708, 713, 718, 723, 728, 732,
	737, 742, 747, 752, 757, 762, 767, 772, 777, 782, 787, 792, 797, 802, 806, 811,
	816, 821, 826, 831, 836, 841, 846, 851, 855, 860, 865, 870, 875, 880, 884, 889,
	894, 899, 904, 908, 913, 918, 923, 927, 932, 937, 941, 946, 951, 955, 960, 965,
	969, 974, 978, 983, 988, 992, 997, 1001, 1005, 1010, 1014, 1019, 1023, 1027, 1032, 1036,
	1040, 1045, 1049, 1053, 1057, 1061, 1066, 1070, 1074, 1078, 1082, 1086, 1090, 1094, 1098, 1102,
	1106, 1109, 1113, 1117, 1121, 1125, 1128, 1132, 1136, 1139, 1143, 1146, 1150, 1153, 1157, 1160,
	1164, 1167, 1170, 1174, 1177, 1180, 1183, 1186, 1190, 1193, 1196, 1199, 1202, 1205, 1207, 1210,
	1213, 1216, 1219, 1221, 1224, 1227, 1229, 1232, 1234, 1237, 1239, 1241, 1244, 1246, 1248, 1251,
	1253, 1255, 1257, 1259, 1261, 1263, 1265, 1267, 1269, 1270, 1272, 1274, 1275, 1277, 1279, 1280,
	1282, 1283, 1284, 1286, 1287, 1288, 1290, 1291, 1292, 1293, 1294, 1295, 1296, 1297, 1297, 1298,
	1299, 1300, 1300, 1301, 1302, 1302, 1303, 1303, 1303, 1304, 1304, 1304, 1304, 1304, 1305, 1305
};

/* Envelope/noise rate tables (blargg): period and phase offset for each
 * 5-bit rate. Rate 0 never fires; rate 31 fires every sample. */
static const uint16_t dsp_rate_values[32] = {
	30721, 2048, 1536, 1280, 1024, 768, 640, 512,
	384, 320, 256, 192, 160, 128, 96, 80,
	64, 48, 40, 32, 24, 20, 16, 12,
	10, 8, 6, 5, 4, 3, 2, 1
};

static const uint16_t dsp_rate_offsets[32] = {
	1, 0, 1040, 536, 0, 1040, 536, 0, 1040, 536, 0, 1040, 536, 0, 1040, 536,
	0, 1040, 536, 0, 1040, 536, 0, 1040, 536, 0, 1040, 536, 0, 1040, 536, 0
};

/* Clamps to [-32768, 32767] (blargg's CLAMP16). */
static SNES_ALWAYSINLINE int dsp_clamp16(int v) {
	int s = v >> 31;
	int m = v ^ s;
	int sat = (m > 0x7FFF) ? 0x7FFF : m;

	return sat ^ s;
}

/* ---------------------------------------------------------------------- */
/* Key-on                                                                  */
/* ---------------------------------------------------------------------- */

static void dsp_key_on(SnesApu* apu, int v) {
	uint8_t* regs = apu->dsp_regs;
	uint8_t* r = &regs[v << 4];
	uint8_t* ram = apu->ram;
	uint16_t dir = (uint16_t)(((uint16_t)regs[0x5D] << 8) + ((uint16_t)r[4] << 2));
	uint16_t addr;
	int i;

	addr = (uint16_t)(ram[dir] | ((uint16_t)ram[(dir + 1u) & 0xFFFFu] << 8));
	apu->dsp_brr_addr[v] = addr;
	apu->dsp_brr_off[v] = 1;
	apu->dsp_brr_end[v] = (uint8_t)(((ram[addr] & 0x03u) == 0x01u) ? 1u : 0u);
	apu->dsp_pitch_cnt[v] = 0x1000u;
	for (i = 0; i < 8; i++) {
		apu->dsp_pool[v][i] = 0;
	}
	apu->dsp_env_state[v] = (uint8_t)(5 << 2); /* key-on delay 5, attack */
	apu->dsp_env_value[v] = 0;
	apu->dsp_env_timer[v] = 0;
	apu->dsp_env_rate[v] = 0xFFu;
	apu->dsp_env_wait[v] = 0;
	apu->dsp_silent_mask = (uint8_t)(apu->dsp_silent_mask & ~(1u << v));
	regs[0x7C] = (uint8_t)(regs[0x7C] & ~(1u << v)); /* clear ENDX bit */
}

/* ---------------------------------------------------------------------- */
/* BRR block decode (four samples per call)                                */
/* ---------------------------------------------------------------------- */

static SNES_ALWAYSINLINE void dsp_decode_brr(SnesApu* apu, int v) {
	uint8_t* regs = apu->dsp_regs;
	uint8_t* r = &regs[v << 4];
	uint8_t* ram = apu->ram;
	uint16_t addr = apu->dsp_brr_addr[v];
	uint8_t off = apu->dsp_brr_off[v];
	uint8_t header = ram[addr];
	int shift = header >> 4;
	int filter = header & 0x0Cu;
	int b0 = ram[(addr + off) & 0xFFFFu];
	int b1 = ram[(addr + (uint8_t)(off + 1u)) & 0xFFFFu];
	int16_t* pool = apu->dsp_pool[v];
	int p1 = pool[7]; /* predictor s-1 (previously newest sample) */
	int p2 = pool[6]; /* predictor s-2 */
	int i;

	/* shift the pool: the previous newer half becomes the older half */
	pool[0] = pool[4];
	pool[1] = pool[5];
	pool[2] = pool[6];
	pool[3] = pool[7];

	for (i = 0; i < 4; i++) {
		int src = (i < 2) ? b0 : b1;
		int s = (src >> ((i & 1) ? 0 : 4)) & 0x0F;

		if (s & 0x08) {
			s -= 16; /* sign-extend the 4-bit nibble */
		}
		s = (int)((unsigned)s << shift); /* shift left on the bit pattern */
		s >>= 1; /* arithmetic shift right (MSVC: two's complement) */
		if (shift >= 0x0D) { /* invalid range: sample saturates */
			s = (s < 0) ? -0x800 : 0; /* == (s >> 25) << 11 */
		}
		if (filter >= 8) {
			int p2s = p2 >> 1;

			s += p1;
			s -= p2s;
			if (filter == 8) {
				/* s += p1 * 0.953125 - p2 * 0.46875 */
				s += p2s >> 4;
				s += (p1 * -3) >> 6;
			} else {
				/* s += p1 * 0.8984375 - p2 * 0.40625 */
				s += (p1 * -13) >> 7;
				s += (p2s * 3) >> 4;
			}
		} else if (filter) {
			/* s += p1 * 0.46875 */
			s += p1 >> 1;
			s += (-p1) >> 5;
		}
		s = dsp_clamp16(s);
		s = (int16_t)(s * 2); /* 15-bit sample -> 16-bit, bit 15 dropped */
		pool[4 + i] = (int16_t)s;
		p2 = p1;
		p1 = s;
	}

	/* advance to the next byte pair / block */
	off = (uint8_t)(off + 2u);
	if (off >= 9u) {
		uint16_t dir = (uint16_t)(((uint16_t)regs[0x5D] << 8) + ((uint16_t)r[4] << 2));
		uint16_t start = (uint16_t)(ram[dir & 0xFFFFu] | ((uint16_t)ram[(dir + 1u) & 0xFFFFu] << 8));
		uint16_t loop_addr = (uint16_t)(ram[(dir + 2u) & 0xFFFFu] | ((uint16_t)ram[(dir + 3u) & 0xFFFFu] << 8));

		if (header & 0x01u) {
			/* end of sample: raise ENDX and jump to the loop block */
			regs[0x7C] = (uint8_t)(regs[0x7C] | (1u << v));
			addr = (header & 0x02u) ? loop_addr : start;
		} else {
			addr = (uint16_t)(addr + 9u);
		}
		off = 1;
	}
	apu->dsp_brr_addr[v] = addr;
	apu->dsp_brr_off[v] = off;
	apu->dsp_brr_end[v] = (uint8_t)(((ram[addr] & 0x03u) == 0x01u) ? 1u : 0u);
}

/* ---------------------------------------------------------------------- */
/* Gaussian interpolation over the four samples around the cursor          */
/* ---------------------------------------------------------------------- */

static SNES_ALWAYSINLINE int dsp_interpolate(SnesApu* apu, int v, int pos) {
	int offset = (pos >> 4) & 0xFF;
	int g = (pos >> 12) - 1; /* pool index; always 0..3 (cursor clamped) */
	const int16_t* pool = apu->dsp_pool[v];
	const int16_t* fwd;
	const int16_t* rev;
	int w0, w1, w2, w3;
	int out;

	w0 = pool[g];
	w1 = pool[g + 1];
	w2 = pool[g + 2];
	w3 = pool[g + 3];
	fwd = &dsp_gauss[255 - offset];
	rev = &dsp_gauss[offset];
	out = (fwd[0] * w0) >> 11;
	out += (fwd[256] * w1) >> 11;
	out += (rev[256] * w2) >> 11;
	out = (int16_t)out; /* middle three taps wrap at 16 bits */
	out += (rev[0] * w3) >> 11;
	out = dsp_clamp16(out);
	out &= ~1;
	return out;
}

/* ---------------------------------------------------------------------- */
/* Envelope (ADSR / GAIN), runs once per sample for the next output       */
/* ---------------------------------------------------------------------- */

static SNES_ALWAYSINLINE void dsp_envelope(SnesApu* apu, int v, uint16_t sample_num) {
	int state = apu->dsp_env_state[v] & 3;
	int env = apu->dsp_env_value[v];
	int hidden = (int)apu->dsp_env_timer[v];
	int rate;

	if (state == 3) { /* release: fixed fast linear decay, every sample */
		env -= 0x80;
		if (env < 0) {
			env = 0;
		}
		apu->dsp_env_value[v] = (int16_t)env;
		return;
	}
	if (apu->dsp_env_direct[v]) {
		env = apu->dsp_env_direct_val[v];
		if (state == 1 && ((env >> 12) == (int)apu->dsp_cfg_sustain_level[v])) {
			state = 2;
			apu->dsp_env_state[v] = (uint8_t)((apu->dsp_env_state[v] & ~3u) | (unsigned)state);
		}
		if (apu->dsp_env_value[v] == (int16_t)env && apu->dsp_env_timer[v] == (uint16_t)env && apu->dsp_env_rate[v] == 31u && apu->dsp_env_wait[v] == 0u) {
			return;
		}
		apu->dsp_env_timer[v] = (uint16_t)env;
		apu->dsp_env_value[v] = (int16_t)env;
		apu->dsp_env_rate[v] = 31u;
		apu->dsp_env_wait[v] = 0;
		return;
	}
	if (apu->dsp_cfg_adsr[v]) {
		if (state != 0) { /* decay / sustain: exponential decrease */
			env -= 0x10;
			env -= env >> 8;
			rate = (state == 1) ? (int)apu->dsp_cfg_decay_rate[v] : (int)apu->dsp_cfg_sustain_rate[v];
		} else { /* attack: linear increase */
			rate = (int)apu->dsp_cfg_attack_rate[v];
			env += (int)apu->dsp_cfg_attack_step[v];
		}
	} else { /* GAIN mode 4..7 (0..3 handled by dsp_env_direct) */
		int mode = (int)apu->dsp_cfg_gain_mode[v];

		rate = (int)apu->dsp_cfg_gain_rate[v];
		if (mode == 4) {
			env -= 0x200; /* linear decrease */
		} else if (mode < 6) {
			env -= 0x10; /* exponential decrease */
			env -= env >> 8;
		} else {
			env += 0x200; /* linear increase */
			if (mode > 6 && (unsigned)hidden >= 0x6000u) {
				env += 0x80 - 0x200; /* bent increase */
			}
		}
	}

	/* decay -> sustain once the sustain level is reached */
	if (state == 1 && ((env >> 12) == (int)apu->dsp_cfg_sustain_level[v])) {
		state = 2;
	}
	hidden = env;
	if ((unsigned)env > 0x7FF0u) {
		env = (env < 0) ? 0 : 0x7FF0;
		if (state == 0) {
			state = 1; /* attack -> decay at full level */
		}
	}
	apu->dsp_env_state[v] = (uint8_t)((apu->dsp_env_state[v] & ~3u) | ((unsigned)state & 3u));
	apu->dsp_env_timer[v] = (uint16_t)hidden;
	{
		uint16_t period = dsp_rate_values[rate];
		uint8_t last_rate = apu->dsp_env_rate[v];

		if (last_rate != (uint8_t)rate) {
			apu->dsp_env_rate[v] = (uint8_t)rate;
			if (rate != 0) {
				apu->dsp_env_wait[v] = (uint16_t)(((uint32_t)sample_num + dsp_rate_offsets[rate]) % period);
			}
		}
		if (rate != 0) {
			uint16_t w = apu->dsp_env_wait[v];

			if (w == 0) {
				apu->dsp_env_value[v] = (int16_t)env;
				apu->dsp_env_wait[v] = (uint16_t)(period - 1u);
			} else {
				apu->dsp_env_wait[v] = (uint16_t)(w - 1u);
			}
		}
	}
}

/* ---------------------------------------------------------------------- */
/* One voice, one sample: returns the post-envelope output                */
/* ---------------------------------------------------------------------- */

static SNES_ALWAYSINLINE int dsp_voice_sample(SnesApu* apu, int v, int prev_out, int* main_out, int* echo_out, uint8_t flg, uint8_t koff, uint8_t pmon, uint8_t non, uint8_t eon, uint16_t sample_num) {
	uint8_t* regs = apu->dsp_regs;
	uint8_t* r = &regs[v << 4];
	uint32_t vbit = 1u << v;
	uint8_t state_byte = apu->dsp_env_state[v];
	int state = state_byte & 3;
	int delay = (state_byte >> 2) & 7;
	int was_delay = delay;
	int pitch;
	int output;
	int env;
	int brr_end;
	uint32_t q;

	if ((state == 3) && (apu->dsp_env_value[v] == 0)) {
		r[8] = 0;
		r[9] = 0;
		apu->dsp_silent_mask |= (uint8_t)vbit;
		return 0;
	}

	/* pitch, modulated by the previous voice's output (PMON, not voice 0) */
	pitch = (int)apu->dsp_cfg_pitch[v];
	if (v > 0 && (pmon & vbit)) {
		pitch += ((prev_out >> 5) * pitch) >> 10;
	}

	/* key-on delay: two forced decodes pre-fill the sample pool */
	if (delay) {
		if (delay == 4 || delay == 3) {
			apu->dsp_pitch_cnt[v] = 0x6000u;
		} else if (delay == 1) {
			apu->dsp_pitch_cnt[v] = 0x1000u; /* anchor for the first real sample */
		}
	}

	/* Cursor q is the reference interp_pos + 0x1000.  Decode when the
	 * window reaches the next 4-sample group (q >= 0x5000), then rebase
	 * to q - 0x4000 so interpolate() always sees g = 0..3. */
	brr_end = apu->dsp_brr_end[v];
	q = apu->dsp_pitch_cnt[v];
	if (q >= 0x5000u) {
		dsp_decode_brr(apu, v);
		q -= 0x4000u;
	}
	apu->dsp_pitch_cnt[v] = q;

	/* interpolated sample, or noise when NON selects it for this voice */
	if (non & vbit) {
		output = (int16_t)(uint16_t)(apu->dsp_noise << 1);
	} else {
		output = dsp_interpolate(apu, v, (int)q);
	}

	/* apply the envelope */
	env = apu->dsp_env_value[v];
	output = ((output * env) >> 15) & ~1;
	r[9] = (uint8_t)((uint16_t)output >> 8); /* OUTX */
	r[8] = (uint8_t)(env >> 8); /* ENVX */

	/* soft reset or a non-looping sample's END forces release */
	if ((flg & 0x80u) || brr_end) {
		state = 3;
		env = 0;
	}
	/* key off */
	if (koff & vbit) {
		state = 3;
	}

	if (was_delay) {
		delay--;
		env = 0; /* never audible during the key-on delay */
		apu->dsp_env_timer[v] = 0;
	}
	apu->dsp_env_state[v] = (uint8_t)((state & 3) | ((delay & 7) << 2));
	apu->dsp_env_value[v] = (int16_t)env;
	if (!delay) {
		dsp_envelope(apu, v, sample_num);
	}
	if (!was_delay) {
		/* advance the cursor (never during the key-on delay) */
		q += (uint32_t)pitch;
		if (q > 0x8FFFu) {
			q = 0x8FFFu; /* interp_pos <= 0x7fff, plus 0x1000 bias */
		}
		apu->dsp_pitch_cnt[v] = q;
	}

	/* mix into the main buses and, with EON, into the echo bus */
	{
		int amp = (output * (int)apu->dsp_vol_l[v]) >> 7;

		main_out[0] = dsp_clamp16(main_out[0] + amp);
		if (eon & vbit) {
			echo_out[0] = dsp_clamp16(echo_out[0] + amp);
		}
		amp = (output * (int)apu->dsp_vol_r[v]) >> 7;
		main_out[1] = dsp_clamp16(main_out[1] + amp);
		if (eon & vbit) {
			echo_out[1] = dsp_clamp16(echo_out[1] + amp);
		}
	}
	return output;
}

/* ---------------------------------------------------------------------- */
/* One 32 kHz stereo sample                                               */
/* ---------------------------------------------------------------------- */

static void dsp_sample(int echo_active) {
	SnesApu* apu = &g_snes.apu;
	uint8_t* regs = apu->dsp_regs;
	uint8_t* ram = apu->ram;
	int main_out[2];
	int echo_out[2];
	int echo_in[2];
	int prev_out = 0;
	int out_l, out_r;
	int v, i, ch;
	uint8_t flg = regs[0x6C];
	uint8_t koff = regs[0x5C];
	uint8_t pmon = regs[0x2D];
	uint8_t non = regs[0x3D];
	uint8_t eon = regs[0x4D];
	uint16_t sample_num;

	main_out[0] = 0;
	main_out[1] = 0;
	echo_out[0] = 0;
	echo_out[1] = 0;

	/* shared rate counter (0..30719) for envelopes and noise */
	if (apu->dsp_sample_num == 0) {
		apu->dsp_sample_num = 30719;
	} else {
		apu->dsp_sample_num--;
	}
	sample_num = (uint16_t)apu->dsp_sample_num;

	/* noise LFSR clock (FLG bits 0-4; rate 0 never advances) */
	{
		int nrate = flg & 0x1F;

		if (apu->dsp_noise_rate != (uint8_t)nrate) {
			apu->dsp_noise_rate = (uint8_t)nrate;
			if (nrate != 0) {
				uint16_t period = dsp_rate_values[nrate];

				apu->dsp_noise_wait = (uint16_t)((sample_num + dsp_rate_offsets[nrate]) % period);
			}
		}
		if (nrate != 0) {
			uint16_t w = apu->dsp_noise_wait;

			if (w == 0) {
				uint32_t noise = apu->dsp_noise;
				uint32_t feedback = ((noise << 13) ^ (noise << 14)) & 0x4000u;

				apu->dsp_noise = (noise >> 1) ^ feedback;
				apu->dsp_noise_wait = (uint16_t)(dsp_rate_values[nrate] - 1u);
			} else {
				apu->dsp_noise_wait = (uint16_t)(w - 1u);
			}
		}
	}

	/* eight voices */
	for (v = 0; v < 8; v++) {
		if (apu->dsp_silent_mask & (uint8_t)(1u << v)) {
			prev_out = 0;
			continue;
		}
		prev_out = dsp_voice_sample(apu, v, prev_out, main_out, echo_out, flg, koff, pmon, non, eon, sample_num);
	}

	/* echo: read the delay line, run the 8-tap FIR over the history.
	 * When EON has never been used and the echo master volumes are zero the
	 * echo output and delay line are identically zero, so the FIR/history
	 * work can be skipped (only the write position advances). */
	{
		int addr = ((int)regs[0x6D] << 8) + ((int)apu->dsp_echo_wpos << 1);

		if (echo_active) {
			int l = (int16_t)(uint16_t)(ram[addr & 0xFFFF] | ((uint16_t)ram[(addr + 1) & 0xFFFF] << 8));
			int r = (int16_t)(uint16_t)(ram[(addr + 2) & 0xFFFF] | ((uint16_t)ram[(addr + 3) & 0xFFFF] << 8));

			for (ch = 0; ch < 2; ch++) {
				int sum = 0;
				int fir;

				for (i = 0; i < 6; i++) {
					sum += (apu->dsp_echo_hist[i][ch] * (int8_t)regs[0x0F + i * 0x10]) >> 6;
				}
				fir = sum + ((apu->dsp_echo_hist[6][ch] * (int8_t)regs[0x6F]) >> 6);
				fir = (int16_t)fir; /* taps 0-6 wrap at 16 bits */
				fir += (int16_t)((apu->dsp_echo_hist[7][ch] * (int8_t)regs[0x7F]) >> 6);
				fir = dsp_clamp16(fir);
				echo_in[ch] = fir & ~1;
			}

			/* shift the history and insert this sample (kept as s >> 1) */
			for (i = 7; i > 0; i--) {
				apu->dsp_echo_hist[i][0] = apu->dsp_echo_hist[i - 1][0];
				apu->dsp_echo_hist[i][1] = apu->dsp_echo_hist[i - 1][1];
			}
			apu->dsp_echo_hist[0][0] = (int16_t)(l >> 1);
			apu->dsp_echo_hist[0][1] = (int16_t)(r >> 1);
		} else {
			echo_in[0] = 0;
			echo_in[1] = 0;
		}

		/* master volume + echo volume */
		out_l = (int16_t)((main_out[0] * (int8_t)regs[0x0C]) >> 7) + (int16_t)((echo_in[0] * (int8_t)regs[0x2C]) >> 7);
		out_l = dsp_clamp16(out_l);
		out_r = (int16_t)((main_out[1] * (int8_t)regs[0x1C]) >> 7) + (int16_t)((echo_in[1] * (int8_t)regs[0x3C]) >> 7);
		out_r = dsp_clamp16(out_r);

		/* global mute (FLG.6) */
		if (flg & 0x40u) {
			out_l = 0;
			out_r = 0;
		}

		/* push the stereo pair; drop it when the consumer is behind */
		{
			uint32_t w = apu->ring_w & (SNES_AUDIO_RING_PAIRS - 1);
			uint32_t ridx = apu->ring_r & (SNES_AUDIO_RING_PAIRS - 1);

			if (((w + 1u) & (SNES_AUDIO_RING_PAIRS - 1)) != ridx) {
				apu->ring[w * 2u] = (int16_t)out_l;
				apu->ring[w * 2u + 1u] = (int16_t)out_r;
				apu->ring_w = (w + 1u) & (SNES_AUDIO_RING_PAIRS - 1);
			}
		}
		apu->dsp_last_out[0] = (int16_t)out_l;
		apu->dsp_last_out[1] = (int16_t)out_r;

		if (echo_active) {
			/* echo feedback (EFB), then write the delay line (FLG.5 = off) */
			for (ch = 0; ch < 2; ch++) {
				int fb = echo_out[ch] + (int16_t)((echo_in[ch] * (int8_t)regs[0x0D]) >> 7);

				fb = dsp_clamp16(fb);
				echo_out[ch] = fb & ~1;
			}
			if ((flg & 0x20u) == 0) {
				ram[addr & 0xFFFF] = (uint8_t)echo_out[0];
				ram[(addr + 1) & 0xFFFF] = (uint8_t)(echo_out[0] >> 8);
				ram[(addr + 2) & 0xFFFF] = (uint8_t)echo_out[1];
				ram[(addr + 3) & 0xFFFF] = (uint8_t)(echo_out[1] >> 8);
			}
		}

		/* advance the delay line; the length is latched at wrap to 0 */
		if (apu->dsp_echo_wpos == 0) {
			/* EDL x 2048 bytes = EDL x 1024 words */
			apu->dsp_echo_len = (uint16_t)((regs[0x7D] & 0x0Fu) * 0x400u);
		}
		apu->dsp_echo_wpos = (uint16_t)(apu->dsp_echo_wpos + 2u);
		if (apu->dsp_echo_wpos >= apu->dsp_echo_len) {
			apu->dsp_echo_wpos = 0;
		}
	}
}

/* ---------------------------------------------------------------------- */
/* Public interface                                                        */
/* ---------------------------------------------------------------------- */

void dsp_run(int spc_cycles) {
	SnesApu* apu = &g_snes.apu;

#if defined(SNES_TEST_SILENT_AUDIO) && SNES_TEST_SILENT_AUDIO
	(void)spc_cycles;
	(void)apu;
	return;
#endif
	if (spc_cycles <= 0) {
		return;
	}
	apu->dsp_cycle_acc += spc_cycles;
	{
		int echo_active = (apu->dsp_echo_dirty || (apu->dsp_regs[0x4D] & 0x7Fu) || apu->dsp_regs[0x2C] != 0u || apu->dsp_regs[0x3C] != 0u);

		while (apu->dsp_cycle_acc >= 32) {
			apu->dsp_cycle_acc -= 32;
			dsp_sample(echo_active);
		}
	}
}

uint8_t dsp_read(uint8_t reg) {
	/* registers $80-$FF read as mirrors of $00-$7F; ENDX/ENVX/OUTX are
	 * maintained by dsp_sample() inside the register file. */
	return g_snes.apu.dsp_regs[reg & 0x7Fu];
}

static void dsp_update_voice_cfg(SnesApu* apu, int v) {
	uint8_t* r = &apu->dsp_regs[v << 4];
	uint8_t r5 = r[5];
	uint8_t r6 = r[6];
	uint8_t r7 = r[7];

	apu->dsp_vol_l[v] = (int8_t)r[0];
	apu->dsp_vol_r[v] = (int8_t)r[1];
	apu->dsp_cfg_pitch[v] = (uint16_t)(r[2] | ((r[3] & 0x3Fu) << 8));
	apu->dsp_cfg_adsr[v] = (uint8_t)((r5 >> 7) & 1u);
	{
		uint8_t ar = (uint8_t)((r5 & 0x0Fu) * 2u + 1u);

		apu->dsp_cfg_attack_rate[v] = ar;
		apu->dsp_cfg_attack_step[v] = (int16_t)((ar < 31u) ? 0x200 : 0x4000);
	}
	apu->dsp_cfg_sustain_rate[v] = (uint8_t)(r6 & 0x1Fu);
	apu->dsp_cfg_decay_rate[v] = (uint8_t)((((r5 >> 3) & 0x0Eu) + 0x10u));
	apu->dsp_cfg_gain_mode[v] = (uint8_t)(r7 >> 5);
	apu->dsp_cfg_gain_rate[v] = (uint8_t)(r7 & 0x1Fu);
	apu->dsp_cfg_gain_level[v] = (int16_t)((r7 & 0x7Fu) << 8);
	if (apu->dsp_cfg_adsr[v]) {
		apu->dsp_cfg_sustain_level[v] = (uint8_t)(r6 >> 5);
		apu->dsp_env_direct[v] = 0;
	} else {
		apu->dsp_cfg_sustain_level[v] = (uint8_t)(r7 >> 5);
		if ((r7 >> 5) < 4u) {
			apu->dsp_env_direct[v] = 1;
			apu->dsp_env_direct_val[v] = (int16_t)((r7 & 0x7Fu) << 8);
		} else {
			apu->dsp_env_direct[v] = 0;
		}
	}
}

void dsp_write(uint8_t reg, uint8_t value) {
	SnesApu* apu = &g_snes.apu;
	int v;

	reg &= 0x7Fu;
	if (reg == 0x4Cu) { /* KON: key on the selected voices immediately */
		apu->dsp_regs[reg] = value;
		for (v = 0; v < 8; v++) {
			if (value & (1u << v)) {
				dsp_key_on(apu, v);
			}
		}
		return;
	}
	if (reg == 0x7Cu) { /* ENDX: any write acknowledges (clears) it */
		apu->dsp_regs[reg] = 0;
		return;
	}
	apu->dsp_regs[reg] = value;
	if (reg == 0x4Du && (value & 0x7Fu) != 0u) {
		apu->dsp_echo_dirty = 1;
	}
	if ((reg & 0x0Fu) <= 7u) {
		int vv = (int)(reg >> 4);

		if ((reg & 0x0Fu) == 5u || (reg & 0x0Fu) == 6u || (reg & 0x0Fu) == 7u) {
			dsp_update_voice_cfg(apu, vv);
		} else if ((reg & 0x0Fu) == 0u) {
			apu->dsp_vol_l[vv] = (int8_t)value;
		} else if ((reg & 0x0Fu) == 1u) {
			apu->dsp_vol_r[vv] = (int8_t)value;
		} else if ((reg & 0x0Fu) == 2u || (reg & 0x0Fu) == 3u) {
			apu->dsp_cfg_pitch[vv] = (uint16_t)(apu->dsp_regs[(vv << 4) + 2] | ((uint16_t)(apu->dsp_regs[(vv << 4) + 3] & 0x3Fu) << 8));
		}
	}
}

void dsp_reset(void) {
	SnesApu* apu = &g_snes.apu;
	int v, i;

	memset(apu->dsp_regs, 0, sizeof(apu->dsp_regs));
	apu->dsp_regs[0x6C] = 0xE0u; /* FLG: soft reset + mute + echo writes off */
	apu->dsp_regs[0x7C] = 0xFFu; /* ENDX: all voices ended at power-on */

	apu->dsp_cycle_acc = 0;
	apu->dsp_sample_num = 0;
	apu->dsp_noise = 0x4000u;
	for (v = 0; v < 8; v++) {
		apu->dsp_pitch_cnt[v] = 0x1000u;
		for (i = 0; i < 8; i++) {
			apu->dsp_pool[v][i] = 0;
		}
		apu->dsp_brr_addr[v] = 0;
		apu->dsp_brr_off[v] = 1;
		apu->dsp_env_state[v] = 0;
		apu->dsp_env_value[v] = 0;
		apu->dsp_env_timer[v] = 0;
		apu->dsp_env_rate[v] = 0xFFu;
		apu->dsp_env_wait[v] = 0;
	}
	apu->dsp_noise_rate = 0xFFu;
	apu->dsp_noise_wait = 0;
	apu->dsp_pending = 0;
	apu->dsp_silent_mask = 0;
	apu->dsp_echo_dirty = 0;
	apu->dsp_dirty = 0;
	apu->dsp_sync_start = 0;
	for (v = 0; v < 8; v++) {
		apu->dsp_brr_end[v] = 0;
		dsp_update_voice_cfg(apu, v);
		apu->dsp_env_direct[v] = 1;
		apu->dsp_env_direct_val[v] = 0;
		apu->dsp_env_rate[v] = 0xFFu;
	}
	for (i = 0; i < 8; i++) {
		apu->dsp_echo_hist[i][0] = 0;
		apu->dsp_echo_hist[i][1] = 0;
	}
	apu->dsp_echo_wpos = 0;
	apu->dsp_echo_len = 0;
	apu->dsp_echo_timer = 0; /* unused: position tracked by wpos/len */
	apu->dsp_last_out[0] = 0;
	apu->dsp_last_out[1] = 0;
	/* ring_r / ring_w belong to snes.c and are intentionally untouched */
}
