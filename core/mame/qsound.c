#include "qsound.h"

#include <stddef.h>
#include <string.h>

#if defined(_MSC_VER)
	#define QS_INLINE __forceinline
	#define QS_NOINLINE __declspec(noinline)
#elif defined(__GNUC__)
	#define QS_INLINE __attribute__((always_inline)) inline
	#define QS_NOINLINE __attribute__((noinline))
#else
	#define QS_INLINE inline
	#define QS_NOINLINE
#endif

#define QSOUND_DSP_ROM_WORDS 0x1000
#define QSOUND_PAN_BASE 0x110
#define QSOUND_PAN_TABLE_SIZE 98
#define QSOUND_FILTER_BASE 0xd53
#define QSOUND_FILTER_ENTRY 95
#define QSOUND_FILTER2_BASE 0xf2e
#define QSOUND_ADPCM_TABLE 0x9dc
#define QSOUND_ECHO_BASE 0x554
#define QSOUND_ECHO_BASE2 0x53c

enum {
	QS_PAN_DRY = 0,
	QS_PAN_WET = QSOUND_PAN_TABLE_SIZE
};

static const int16_t qsound_dry_mix_table[33] = {
	-16384, -16384, -16384, -16384, -16384, -16384, -16384, -16384,
	-16384, -16384, -16384, -16384, -16384, -16384, -16384, -16384,
	-16384, -14746, -13107, -11633, -10486, -9175, -8520, -7209,
	-6226, -5226, -4588, -3768, -3277, -2703, -2130, -1802,
	0
};

static const int16_t qsound_wet_mix_table[33] = {
	0, -1638, -1966, -2458, -2949, -3441, -4096, -4669,
	-4915, -5120, -5489, -6144, -7537, -8831, -9339, -9830,
	-10240, -10322, -10486, -10568, -10650, -11796, -12288, -12288,
	-12534, -12648, -12780, -12829, -12943, -13107, -13418, -14090,
	-16384
};

static const int16_t qsound_linear_mix_table[33] = {
	-16379, -16338, -16257, -16135, -15973, -15772, -15531, -15251,
	-14934, -14580, -14189, -13763, -13303, -12810, -12284, -11729,
	-11729, -11144, -10531, -9893, -9229, -8543, -7836, -7109,
	-6364, -5604, -4829, -4043, -3246, -2442, -1631, -817,
	0
};

static const int16_t qsound_filter_data[5][95] = {
	{
		// d53 - 0
		0,
		0,
		0,
		6,
		44,
		-24,
		-53,
		-10,
		59,
		-40,
		-27,
		1,
		39,
		-27,
		56,
		127,
		174,
		36,
		-13,
		49,
		212,
		142,
		143,
		-73,
		-20,
		66,
		-108,
		-117,
		-399,
		-265,
		-392,
		-569,
		-473,
		-71,
		95,
		-319,
		-218,
		-230,
		331,
		638,
		449,
		477,
		-180,
		532,
		1107,
		750,
		9899,
		3828,
		-2418,
		1071,
		-176,
		191,
		-431,
		64,
		117,
		-150,
		-274,
		-97,
		-238,
		165,
		166,
		250,
		-19,
		4,
		37,
		204,
		186,
		-6,
		140,
		-77,
		-1,
		1,
		18,
		-10,
		-151,
		-149,
		-103,
		-9,
		55,
		23,
		-102,
		-97,
		-11,
		13,
		-48,
		-27,
		5,
		18,
		-61,
		-30,
		64,
		72,
		0,
		0,
		0,
	},
	{
		// db2 - 1 - default left filter
		0,
		0,
		0,
		85,
		24,
		-76,
		-123,
		-86,
		-29,
		-14,
		-20,
		-7,
		6,
		-28,
		-87,
		-89,
		-5,
		100,
		154,
		160,
		150,
		118,
		41,
		-48,
		-78,
		-23,
		59,
		83,
		-2,
		-176,
		-333,
		-344,
		-203,
		-66,
		-39,
		2,
		224,
		495,
		495,
		280,
		432,
		1340,
		2483,
		5377,
		1905,
		658,
		0,
		97,
		347,
		285,
		35,
		-95,
		-78,
		-82,
		-151,
		-192,
		-171,
		-149,
		-147,
		-113,
		-22,
		71,
		118,
		129,
		127,
		110,
		71,
		31,
		20,
		36,
		46,
		23,
		-27,
		-63,
		-53,
		-21,
		-19,
		-60,
		-92,
		-69,
		-12,
		25,
		29,
		30,
		40,
		41,
		29,
		30,
		46,
		39,
		-15,
		-74,
		0,
		0,
		0,
	},
	{
		// e11 - 2 - default right filter
		0,
		0,
		0,
		23,
		42,
		47,
		29,
		10,
		2,
		-14,
		-54,
		-92,
		-93,
		-70,
		-64,
		-77,
		-57,
		18,
		94,
		113,
		87,
		69,
		67,
		50,
		25,
		29,
		58,
		62,
		24,
		-39,
		-131,
		-256,
		-325,
		-234,
		-45,
		58,
		78,
		223,
		485,
		496,
		127,
		6,
		857,
		2283,
		2683,
		4928,
		1328,
		132,
		79,
		314,
		189,
		-80,
		-90,
		35,
		-21,
		-186,
		-195,
		-99,
		-136,
		-258,
		-189,
		82,
		257,
		185,
		53,
		41,
		84,
		68,
		38,
		63,
		77,
		14,
		-60,
		-71,
		-71,
		-120,
		-151,
		-84,
		14,
		29,
		-8,
		7,
		66,
		69,
		12,
		-3,
		54,
		92,
		52,
		-6,
		-15,
		-2,
		0,
		0,
		0,
	},
	{
		// e70 - 3
		0,
		0,
		0,
		2,
		-28,
		-37,
		-17,
		0,
		-9,
		-22,
		-3,
		35,
		52,
		39,
		20,
		7,
		-6,
		2,
		55,
		121,
		129,
		67,
		8,
		1,
		9,
		-6,
		-16,
		16,
		66,
		96,
		118,
		130,
		75,
		-47,
		-92,
		43,
		223,
		239,
		151,
		219,
		440,
		475,
		226,
		206,
		940,
		2100,
		2663,
		4980,
		865,
		49,
		-33,
		186,
		231,
		103,
		42,
		114,
		191,
		184,
		116,
		29,
		-47,
		-72,
		-21,
		60,
		96,
		68,
		31,
		32,
		63,
		87,
		76,
		39,
		7,
		14,
		55,
		85,
		67,
		18,
		-12,
		-3,
		21,
		34,
		29,
		6,
		-27,
		-49,
		-37,
		-2,
		16,
		0,
		-21,
		-16,
		0,
		0,
		0,
	},
	{
		// ecf - 4
		0,
		0,
		0,
		48,
		7,
		-22,
		-29,
		-10,
		24,
		54,
		59,
		29,
		-36,
		-117,
		-185,
		-213,
		-185,
		-99,
		13,
		90,
		83,
		24,
		-5,
		23,
		53,
		47,
		38,
		56,
		67,
		57,
		75,
		107,
		16,
		-242,
		-440,
		-355,
		-120,
		-33,
		-47,
		152,
		501,
		472,
		-57,
		-292,
		544,
		1937,
		2277,
		6145,
		1240,
		153,
		47,
		200,
		152,
		36,
		64,
		134,
		74,
		-82,
		-208,
		-266,
		-268,
		-188,
		-42,
		65,
		74,
		56,
		89,
		133,
		114,
		44,
		-3,
		-1,
		17,
		29,
		29,
		-2,
		-76,
		-156,
		-187,
		-151,
		-85,
		-31,
		-5,
		7,
		20,
		32,
		24,
		-5,
		-20,
		6,
		48,
		62,
		0,
		0,
		0,
	}
};

static const int16_t qsound_filter_data2[209] = {
	// f2e - following 95 values used for "disable output" filter
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0,

	// f73 - following 45 values used for "mode 2" filter (overlaps with f2e)
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0,
	-371, -196, -268, -512, -303, -315, -184, -76, 276, -256, 298, 196, 990, 236, 1114, -126, 4377, 6549, 791,

	// fa0 - filtering disabled (for 95-taps) (use fa3 or fa4 for mode2 filters)
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, -16384, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

static const int16_t adpcm_step_table[16] = {
	154, 154, 128, 102, 77, 58, 58, 58,
	58, 58, 58, 58, 77, 102, 128, 154
};

static int16_t qsound_dsp_rom[QSOUND_DSP_ROM_WORDS];
static int qsound_tables_ready;
static const uint8_t qsound_silence_byte;

static QS_INLINE int32_t qsound_clamp32(int32_t v, int32_t low, int32_t high) {
	return (v > high) ? high : ((v < low) ? low : v);
}

static QS_INLINE int qsound_abs(int v) {
	return (v < 0) ? -v : v;
}

static void qsound_build_tables(void) {
	if (qsound_tables_ready) {
		return;
	}
	memset(qsound_dsp_rom, 0, sizeof(qsound_dsp_rom));
	for (int i = 0; i < QSOUND_PAN_TABLE_SIZE; i++) {
		int16_t dry_l = 0;
		int16_t dry_r = 0;
		int16_t wet_l = 0;
		int16_t wet_r = 0;

		if (i <= 32) {
			dry_l = qsound_dry_mix_table[i];
			dry_r = qsound_dry_mix_table[32 - i];
			wet_l = qsound_wet_mix_table[i];
			wet_r = qsound_wet_mix_table[32 - i];
		} else if ((i >= 0x30) && (i <= 0x50)) {
			int j = i - 0x30;

			dry_l = qsound_linear_mix_table[j];
			dry_r = qsound_linear_mix_table[32 - j];
		}
		qsound_dsp_rom[QSOUND_PAN_BASE + i] = dry_l;
		qsound_dsp_rom[QSOUND_PAN_BASE + QSOUND_PAN_TABLE_SIZE + i] = wet_l;
		qsound_dsp_rom[QSOUND_PAN_BASE + (QSOUND_PAN_TABLE_SIZE * 2) + i] = dry_r;
		qsound_dsp_rom[QSOUND_PAN_BASE + (QSOUND_PAN_TABLE_SIZE * 3) + i] = wet_r;
	}
	{
		int index = 0;

		for (int table = 0; table < 5; table++) {
			for (int tap = 0; tap < QSOUND_FILTER_ENTRY; tap++) {
				qsound_dsp_rom[QSOUND_FILTER_BASE + index++] = qsound_filter_data[table][tap];
			}
		}
	}
	for (int i = 0; i < 209; i++) {
		qsound_dsp_rom[QSOUND_FILTER2_BASE + i] = qsound_filter_data2[i];
	}
	for (int i = 0; i < 16; i++) {
		qsound_dsp_rom[QSOUND_ADPCM_TABLE + 8 + i] = adpcm_step_table[i];
	}
	qsound_tables_ready = 1;
}

static QS_INLINE int16_t qsound_read_dsp_rom(uint16_t addr) {
	return qsound_dsp_rom[addr & (QSOUND_DSP_ROM_WORDS - 1u)];
}

static QS_NOINLINE void qsound_update_pan(QSound* q, int index) {
	uint16_t pan_index = q->voice_pan[index];

	q->pan_dry_l[index] = qsound_read_dsp_rom((uint16_t)(pan_index + QS_PAN_DRY));
	q->pan_wet_l[index] = qsound_read_dsp_rom((uint16_t)(pan_index + QS_PAN_WET));
	q->pan_dry_r[index] = qsound_read_dsp_rom((uint16_t)(pan_index + (QSOUND_PAN_TABLE_SIZE * 2) + QS_PAN_DRY));
	q->pan_wet_r[index] = qsound_read_dsp_rom((uint16_t)(pan_index + (QSOUND_PAN_TABLE_SIZE * 2) + QS_PAN_WET));
}

static QS_INLINE int16_t qsound_read_sample(QSound* q, uint16_t bank, uint16_t address) {
	uint32_t rom_addr;

	if (q->rom_data == NULL) {
		return 0;
	}
	bank &= 0x7FFFu;
	rom_addr = ((uint32_t)bank << 16) | (uint32_t)address;
	rom_addr &= q->rom_mask;
	return (int16_t)((uint16_t)q->rom_data[rom_addr] << 8);
}

static void qsound_init_register_map(QSound* q) {
	memset(q->register_map, 0, sizeof(q->register_map));
	for (int i = 0; i < 16; i++) {
		q->register_map[(i << 3) + 0] = (uint16_t*)&q->voice[(i + 1) % 16].bank;
		q->register_map[(i << 3) + 1] = (uint16_t*)&q->voice[i].addr;
		q->register_map[(i << 3) + 2] = (uint16_t*)&q->voice[i].rate;
		q->register_map[(i << 3) + 3] = (uint16_t*)&q->voice[i].phase;
		q->register_map[(i << 3) + 4] = (uint16_t*)&q->voice[i].loop_len;
		q->register_map[(i << 3) + 5] = (uint16_t*)&q->voice[i].end_addr;
		q->register_map[(i << 3) + 6] = (uint16_t*)&q->voice[i].volume;
		q->register_map[i + 0x80] = (uint16_t*)&q->voice_pan[i];
		q->register_map[i + 0xba] = (uint16_t*)&q->voice[i].echo;
	}
	for (int i = 0; i < 3; i++) {
		q->register_map[(i << 2) + 0xca] = (uint16_t*)&q->adpcm[i].start_addr;
		q->register_map[(i << 2) + 0xcb] = (uint16_t*)&q->adpcm[i].end_addr;
		q->register_map[(i << 2) + 0xcc] = (uint16_t*)&q->adpcm[i].bank;
		q->register_map[(i << 2) + 0xcd] = (uint16_t*)&q->adpcm[i].volume;
		q->register_map[i + 0xd6] = (uint16_t*)&q->adpcm[i].flag;
		q->register_map[i + 0x90] = (uint16_t*)&q->voice_pan[16 + i];
	}
	q->register_map[0x93] = (uint16_t*)&q->echo.feedback;
	q->register_map[0xd9] = (uint16_t*)&q->echo.end_pos;
	q->register_map[0xe2] = (uint16_t*)&q->delay_update;
	q->register_map[0xe3] = (uint16_t*)&q->next_state;
	for (int i = 0; i < 2; i++) {
		q->register_map[(i << 1) + 0xda] = (uint16_t*)&q->filter[i].table_pos;
		q->register_map[(i << 1) + 0xde] = (uint16_t*)&q->wet[i].delay;
		q->register_map[(i << 1) + 0xe4] = (uint16_t*)&q->wet[i].volume;
		q->register_map[(i << 1) + 0xdb] = (uint16_t*)&q->alt_filter[i].table_pos;
		q->register_map[(i << 1) + 0xdf] = (uint16_t*)&q->dry[i].delay;
		q->register_map[(i << 1) + 0xe5] = (uint16_t*)&q->dry[i].volume;
	}
}

void qsound_init(QSound* q, const uint8_t* sample_rom, uint32_t sample_rom_size) {
	qsound_build_tables();
	memset(q, 0, sizeof(*q));
	q->rom_data = sample_rom;
	if (sample_rom_size > 0u) {
		uint32_t mask = 1u;

		while ((mask << 1) < sample_rom_size) {
			mask <<= 1;
		}
		q->rom_mask = (mask << 1) - 1u;
	} else {
		q->rom_mask = 0;
	}
	qsound_init_register_map(q);
	qsound_reset(q);
}

void qsound_reset(QSound* q) {
	q->ready_flag = 0;
	q->out[0] = 0;
	q->out[1] = 0;
	q->state = QS_STATE_BOOT;
	q->state_counter = 0;
}

uint8_t qsound_read(QSound* q) {
	return (uint8_t)q->ready_flag;
}

void qsound_write(QSound* q, uint8_t offset, uint8_t data) {
	uint16_t* destination;

	switch (offset) {
		case 0:
			q->data_latch = (uint16_t)((q->data_latch & 0x00FFu) | ((uint16_t)data << 8));
			break;
		case 1:
			q->data_latch = (uint16_t)((q->data_latch & 0xFF00u) | data);
			break;
		case 2:
			destination = q->register_map[data];
			if (destination != NULL) {
				*destination = q->data_latch;
			}
			if ((data >= 0x80u) && (data < 0x90u)) {
				qsound_update_pan(q, (int)(data - 0x80u));
			} else if ((data >= 0x90u) && (data < 0x93u)) {
				qsound_update_pan(q, 16 + (int)(data - 0x90u));
			}
			if (q->ready_flag) {
				q->ready_flag = 0;
			}
			break;
		default:
			break;
	}
}

static QS_INLINE int16_t qsound_voice_update(QSound* q, const uint8_t* rom_data, uint32_t rom_mask, QSoundVoice* v, int32_t* echo_out) {
	int16_t output = 0;
	int32_t new_phase;

	if (v->volume != 0) {
		uint32_t rom_addr = (((uint32_t)(v->bank & 0x7FFFu) << 16) | (uint16_t)v->addr) & rom_mask;
		int16_t sample = (int16_t)((uint16_t)rom_data[rom_addr] << 8);

		(void)q;
		output = (int16_t)(((int32_t)v->volume * (int32_t)sample) >> 14);
		if ((output != 0) && (v->echo != 0)) {
			*echo_out += ((int32_t)output * (int32_t)v->echo) << 2;
		}
	}
	new_phase = (int32_t)v->rate + (((int32_t)v->addr * 4096) | ((int32_t)v->phase >> 4));
	if ((new_phase >> 12) >= (int32_t)v->end_addr) {
		new_phase -= (int32_t)v->loop_len * 4096;
	}
	if (new_phase < -0x8000000) {
		new_phase = -0x8000000;
	} else if (new_phase > 0x7FFFFFF) {
		new_phase = 0x7FFFFFF;
	}
	v->addr = (int16_t)(new_phase >> 12);
	v->phase = (uint16_t)(((uint32_t)new_phase << 4) & 0xFFFFu);
	return output;
}

static int16_t qsound_adpcm_update(QSound* q, QSoundAdpcm* v, int16_t curr_sample, int nibble) {
	int8_t step;
	int32_t delta;

	if ((v->cur_vol == 0) && (v->flag == 0)) {
		return 0;
	}
	if (!nibble) {
		if (v->cur_addr == v->end_addr) {
			v->cur_vol = 0;
		}
		if (v->flag) {
			curr_sample = 0;
			v->flag = 0;
			v->step_size = 10;
			v->cur_vol = v->volume;
			v->cur_addr = v->start_addr;
		}
		step = (int8_t)(qsound_read_sample(q, v->bank, v->cur_addr) >> 8);
	} else {
		step = (int8_t)(qsound_read_sample(q, v->bank, v->cur_addr++) >> 4);
	}
	step >>= 4;
	delta = ((1 + qsound_abs((int)step << 1)) * (int32_t)v->step_size) >> 1;
	if (step <= 0) {
		delta = -delta;
	}
	delta += curr_sample;
	delta = qsound_clamp32(delta, -32768, 32767);
	v->step_size = (int16_t)(qsound_clamp32(((int32_t)qsound_read_dsp_rom(QSOUND_ADPCM_TABLE + 8 + step) * (int32_t)v->step_size) >> 6, 1, 2000));
	return (int16_t)((delta * (int32_t)v->cur_vol) >> 16);
}

static QS_INLINE int16_t qsound_echo_apply(QSoundEcho* echo, int32_t input) {
	int32_t old_sample = echo->delay_line[echo->delay_pos];
	int32_t last_sample = echo->last_sample;
	int32_t new_sample;

	echo->last_sample = (int16_t)old_sample;
	old_sample = (old_sample + last_sample) >> 1;
	new_sample = input + ((old_sample * (int32_t)echo->feedback) << 2);
	echo->delay_line[echo->delay_pos++] = (int16_t)(new_sample >> 16);
	if (echo->delay_pos >= echo->length) {
		echo->delay_pos = 0;
	}
	return (int16_t)old_sample;
}

static QS_INLINE int32_t qsound_fir_apply(QSoundFir* fir, int16_t input) {
	const int32_t* taps = fir->taps;
	const int16_t* delay;
	uint32_t output = 0;
	int count = fir->tap_count - 1;
	int pos = fir->delay_pos;
	int tap;

	if (count <= 0) {
		return 0;
	}
	delay = fir->delay_line + pos;
	{
		uint32_t o0 = 0;
		uint32_t o1 = 0;
		uint32_t o2 = 0;
		uint32_t o3 = 0;

		for (tap = 0; (tap + 3) < count; tap += 4) {
			o0 -= (uint32_t)taps[tap] * (uint32_t)(int32_t)delay[tap];
			o1 -= (uint32_t)taps[tap + 1] * (uint32_t)(int32_t)delay[tap + 1];
			o2 -= (uint32_t)taps[tap + 2] * (uint32_t)(int32_t)delay[tap + 2];
			o3 -= (uint32_t)taps[tap + 3] * (uint32_t)(int32_t)delay[tap + 3];
		}
		output = o0 + o1 + o2 + o3;
		for (; tap < count; tap++) {
			output -= (uint32_t)taps[tap] * (uint32_t)(int32_t)delay[tap];
		}
	}
	output -= (uint32_t)taps[count] * (uint32_t)(int32_t)input;
	fir->delay_line[pos] = input;
	fir->delay_line[pos + count] = input;
	pos++;
	if (pos >= count) {
		pos = 0;
	}
	fir->delay_pos = pos;
	return (int32_t)output;
}

/* Mode 1 always uses the fixed 95-tap filter on both channels. Process the
 * pair together so the tap loop, delay pointers and branch overhead are shared. */
static QS_NOINLINE void qsound_fir95_pair(QSoundFir* fir0, QSoundFir* fir1, int16_t in0, int16_t in1, int32_t* out0, int32_t* out1) {
	const int32_t* taps0 = fir0->taps;
	const int32_t* taps1 = fir1->taps;
	int pos0 = fir0->delay_pos;
	int pos1 = fir1->delay_pos;
	const int16_t* d0 = fir0->delay_line + pos0;
	const int16_t* d1 = fir1->delay_line + pos1;
	uint32_t a0 = 0, a1 = 0, a2 = 0, a3 = 0;
	uint32_t b0 = 0, b1 = 0, b2 = 0, b3 = 0;
	uint32_t oa, ob;

	for (int tap = 0; tap < 88; tap += 8) {
		a0 -= (uint32_t)taps0[tap] * (uint32_t)(int32_t)d0[tap];
		b0 -= (uint32_t)taps1[tap] * (uint32_t)(int32_t)d1[tap];
		a1 -= (uint32_t)taps0[tap + 1] * (uint32_t)(int32_t)d0[tap + 1];
		b1 -= (uint32_t)taps1[tap + 1] * (uint32_t)(int32_t)d1[tap + 1];
		a2 -= (uint32_t)taps0[tap + 2] * (uint32_t)(int32_t)d0[tap + 2];
		b2 -= (uint32_t)taps1[tap + 2] * (uint32_t)(int32_t)d1[tap + 2];
		a3 -= (uint32_t)taps0[tap + 3] * (uint32_t)(int32_t)d0[tap + 3];
		b3 -= (uint32_t)taps1[tap + 3] * (uint32_t)(int32_t)d1[tap + 3];
		a0 -= (uint32_t)taps0[tap + 4] * (uint32_t)(int32_t)d0[tap + 4];
		b0 -= (uint32_t)taps1[tap + 4] * (uint32_t)(int32_t)d1[tap + 4];
		a1 -= (uint32_t)taps0[tap + 5] * (uint32_t)(int32_t)d0[tap + 5];
		b1 -= (uint32_t)taps1[tap + 5] * (uint32_t)(int32_t)d1[tap + 5];
		a2 -= (uint32_t)taps0[tap + 6] * (uint32_t)(int32_t)d0[tap + 6];
		b2 -= (uint32_t)taps1[tap + 6] * (uint32_t)(int32_t)d1[tap + 6];
		a3 -= (uint32_t)taps0[tap + 7] * (uint32_t)(int32_t)d0[tap + 7];
		b3 -= (uint32_t)taps1[tap + 7] * (uint32_t)(int32_t)d1[tap + 7];
	}
	oa = a0 + a1 + a2 + a3;
	ob = b0 + b1 + b2 + b3;
	for (int tap = 88; tap < 94; tap++) {
		oa -= (uint32_t)taps0[tap] * (uint32_t)(int32_t)d0[tap];
		ob -= (uint32_t)taps1[tap] * (uint32_t)(int32_t)d1[tap];
	}
	oa -= (uint32_t)taps0[94] * (uint32_t)(int32_t)in0;
	ob -= (uint32_t)taps1[94] * (uint32_t)(int32_t)in1;
	*out0 = (int32_t)oa;
	*out1 = (int32_t)ob;
	fir0->delay_line[pos0] = in0;
	fir0->delay_line[pos0 + 94] = in0;
	pos0++;
	if (pos0 >= 94) {
		pos0 = 0;
	}
	fir0->delay_pos = pos0;
	fir1->delay_line[pos1] = in1;
	fir1->delay_line[pos1 + 94] = in1;
	pos1++;
	if (pos1 >= 94) {
		pos1 = 0;
	}
	fir1->delay_pos = pos1;
}

static QS_INLINE int32_t qsound_delay_apply(QSoundDelay* delay, int32_t input) {
	int32_t output;

	delay->delay_line[delay->write_pos++] = (int16_t)(input >> 16);
	if (delay->write_pos >= 51) {
		delay->write_pos = 0;
	}
	output = (int32_t)delay->delay_line[delay->read_pos++] * (int32_t)delay->volume;
	if (delay->read_pos >= 51) {
		delay->read_pos = 0;
	}
	return output;
}

static QS_INLINE void qsound_delay_update(QSoundDelay* delay) {
	int new_read_pos = ((int)delay->write_pos - (int)delay->delay) % 51;

	if (new_read_pos < 0) {
		new_read_pos += 51;
	}
	delay->read_pos = (int16_t)new_read_pos;
}

static void qsound_refresh_filter_1(QSound* q) {
	for (int ch = 0; ch < 2; ch++) {
		q->filter[ch].delay_pos = 0;
		q->filter[ch].tap_count = 95;
		for (int i = 0; i < 95; i++) {
			q->filter[ch].taps[i] = (int32_t)qsound_read_dsp_rom((uint16_t)(q->filter[ch].table_pos + i)) << 2;
		}
	}
	q->state = QS_STATE_NORMAL1;
	q->next_state = QS_STATE_NORMAL1;
}

static void qsound_refresh_filter_2(QSound* q) {
	for (int ch = 0; ch < 2; ch++) {
		q->filter[ch].delay_pos = 0;
		q->filter[ch].tap_count = 45;
		for (int i = 0; i < 45; i++) {
			q->filter[ch].taps[i] = (int32_t)qsound_read_dsp_rom((uint16_t)(q->filter[ch].table_pos + i)) << 2;
		}
		q->alt_filter[ch].delay_pos = 0;
		q->alt_filter[ch].tap_count = 44;
		for (int i = 0; i < 44; i++) {
			q->alt_filter[ch].taps[i] = (int32_t)qsound_read_dsp_rom((uint16_t)(q->alt_filter[ch].table_pos + i)) << 2;
		}
	}
	q->state = QS_STATE_NORMAL2;
	q->next_state = QS_STATE_NORMAL2;
}

static void qsound_state_init(QSound* q) {
	int mode = (q->state == QS_STATE_INIT2) ? 1 : 0;

	if (q->state_counter >= 2) {
		q->state_counter = 0;
		q->state = q->next_state;
		return;
	}
	if (q->state_counter == 1) {
		q->state_counter++;
		return;
	}
	memset(q->voice, 0, sizeof(q->voice));
	memset(q->adpcm, 0, sizeof(q->adpcm));
	memset(q->filter, 0, sizeof(q->filter));
	memset(q->alt_filter, 0, sizeof(q->alt_filter));
	memset(q->wet, 0, sizeof(q->wet));
	memset(q->dry, 0, sizeof(q->dry));
	memset(&q->echo, 0, sizeof(q->echo));
	for (int i = 0; i < 19; i++) {
		q->voice_pan[i] = QSOUND_PAN_BASE + 0x10;
		q->voice_output[i] = 0;
		qsound_update_pan(q, i);
	}
	for (int i = 0; i < 16; i++) {
		q->voice[i].bank = 0x8000;
	}
	for (int i = 0; i < 3; i++) {
		q->adpcm[i].bank = 0x8000;
	}
	if (mode == 0) {
		q->wet[0].delay = 0;
		q->dry[0].delay = 46;
		q->wet[1].delay = 0;
		q->dry[1].delay = 48;
		q->filter[0].table_pos = QSOUND_FILTER_BASE + (QSOUND_FILTER_ENTRY * 1);
		q->filter[1].table_pos = QSOUND_FILTER_BASE + (QSOUND_FILTER_ENTRY * 2);
		q->echo.end_pos = QSOUND_ECHO_BASE + 6;
		q->next_state = QS_STATE_REFRESH1;
	} else {
		q->wet[0].delay = 1;
		q->dry[0].delay = 0;
		q->wet[1].delay = 0;
		q->dry[1].delay = 0;
		q->filter[0].table_pos = 0xf73;
		q->filter[1].table_pos = 0xfa4;
		q->alt_filter[0].table_pos = 0xf73;
		q->alt_filter[1].table_pos = 0xfa4;
		q->echo.end_pos = QSOUND_ECHO_BASE2 + 6;
		q->next_state = QS_STATE_REFRESH2;
	}
	q->wet[0].volume = 0x3fff;
	q->dry[0].volume = 0x3fff;
	q->wet[1].volume = 0x3fff;
	q->dry[1].volume = 0x3fff;
	q->delay_update = 1;
	if (q->ready_flag) {
		q->ready_flag = 0;
	}
	q->state_counter = 1;
}

static void qsound_state_normal1(QSound* q) {
	int32_t echo_input = 0;
	int16_t echo_output;
	int32_t dry_l = 0;
	int32_t wet_l = 0;
	int32_t dry_r = 0;
	int32_t wet_r = 0;
	int32_t out_l;
	int32_t out_r;
	const uint8_t* rom_data = q->rom_data;
	uint32_t rom_mask = q->rom_mask;

	if (rom_data == NULL) {
		rom_data = &qsound_silence_byte;
		rom_mask = 0;
	}
	if (!q->ready_flag) {
		q->ready_flag = 0x80;
	}
	q->echo.length = (int16_t)(q->echo.end_pos - QSOUND_ECHO_BASE);
	q->echo.length = (int16_t)qsound_clamp32(q->echo.length, 0, 1024);
	for (int i = 0; i < 16; i++) {
		int16_t voice_out = qsound_voice_update(q, rom_data, rom_mask, &q->voice[i], &echo_input);
		int32_t v = (int32_t)voice_out;

		if (v != 0) {
			dry_l -= v * (int32_t)q->pan_dry_l[i];
			wet_l -= v * (int32_t)q->pan_wet_l[i];
			dry_r -= v * (int32_t)q->pan_dry_r[i];
			wet_r -= v * (int32_t)q->pan_wet_r[i];
		}
	}
	{
		int adpcm_voice = q->state_counter % 3;
		QSoundAdpcm* adpcm = &q->adpcm[adpcm_voice];

		if ((adpcm->cur_vol == 0) && (adpcm->flag == 0)) {
			q->voice_output[16 + adpcm_voice] = 0;
		} else {
			q->voice_output[16 + adpcm_voice] = qsound_adpcm_update(q, adpcm, q->voice_output[16 + adpcm_voice], q->state_counter / 3);
		}
	}
	for (int i = 16; i < 19; i++) {
		int32_t v = (int32_t)q->voice_output[i];

		if (v != 0) {
			dry_l -= v * (int32_t)q->pan_dry_l[i];
			wet_l -= v * (int32_t)q->pan_wet_l[i];
			dry_r -= v * (int32_t)q->pan_dry_r[i];
			wet_r -= v * (int32_t)q->pan_wet_r[i];
		}
	}
	echo_output = qsound_echo_apply(&q->echo, echo_input);
	dry_l += (int32_t)echo_output << 14;
	wet_r += (int32_t)echo_output << 14;
	dry_l = qsound_clamp32(dry_l, -0x1fffffff, 0x1fffffff) * 4;
	wet_l = qsound_clamp32(wet_l, -0x1fffffff, 0x1fffffff) * 4;
	dry_r = qsound_clamp32(dry_r, -0x1fffffff, 0x1fffffff) * 4;
	wet_r = qsound_clamp32(wet_r, -0x1fffffff, 0x1fffffff) * 4;
	qsound_fir95_pair(&q->filter[0], &q->filter[1], (int16_t)(wet_l >> 16), (int16_t)(wet_r >> 16), &wet_l, &wet_r);
	out_l = qsound_delay_apply(&q->wet[0], wet_l) + qsound_delay_apply(&q->dry[0], dry_l);
	out_r = qsound_delay_apply(&q->wet[1], wet_r) + qsound_delay_apply(&q->dry[1], dry_r);
	out_l = (out_l + 0x2000) & ~0x3fff;
	out_r = (out_r + 0x2000) & ~0x3fff;
	q->out[0] = (int16_t)qsound_clamp32(out_l >> 14, -0x7fff, 0x7fff);
	q->out[1] = (int16_t)qsound_clamp32(out_r >> 14, -0x7fff, 0x7fff);
	if (q->delay_update) {
		qsound_delay_update(&q->wet[0]);
		qsound_delay_update(&q->dry[0]);
		qsound_delay_update(&q->wet[1]);
		qsound_delay_update(&q->dry[1]);
	}
	q->delay_update = 0;
	q->state_counter++;
	if (q->state_counter > 5) {
		q->state_counter = 0;
		q->state = q->next_state;
	}
}

static void qsound_state_normal(QSound* q) {
	int32_t echo_input = 0;
	int16_t echo_output;
	int32_t dry_l = 0;
	int32_t wet_l = 0;
	int32_t dry_r = 0;
	int32_t wet_r = 0;
	int mode2;
	const uint8_t* rom_data = q->rom_data;
	uint32_t rom_mask = q->rom_mask;

	if (rom_data == NULL) {
		rom_data = &qsound_silence_byte;
		rom_mask = 0;
	}
	if (!q->ready_flag) {
		q->ready_flag = 0x80;
	}
	mode2 = (q->state == QS_STATE_NORMAL2);
	if (mode2) {
		q->echo.length = (int16_t)(q->echo.end_pos - QSOUND_ECHO_BASE2);
	} else {
		q->echo.length = (int16_t)(q->echo.end_pos - QSOUND_ECHO_BASE);
	}
	q->echo.length = (int16_t)qsound_clamp32(q->echo.length, 0, 1024);
	for (int i = 0; i < 16; i++) {
		int16_t voice_out = qsound_voice_update(q, rom_data, rom_mask, &q->voice[i], &echo_input);
		int32_t v = (int32_t)voice_out;

		if (v != 0) {
			dry_l -= v * (int32_t)q->pan_dry_l[i];
			wet_l -= v * (int32_t)q->pan_wet_l[i];
			dry_r -= v * (int32_t)q->pan_dry_r[i];
			wet_r -= v * (int32_t)q->pan_wet_r[i];
		}
	}
	{
		int adpcm_voice = q->state_counter % 3;
		QSoundAdpcm* adpcm = &q->adpcm[adpcm_voice];

		if ((adpcm->cur_vol == 0) && (adpcm->flag == 0)) {
			q->voice_output[16 + adpcm_voice] = 0;
		} else {
			q->voice_output[16 + adpcm_voice] = qsound_adpcm_update(q, adpcm, q->voice_output[16 + adpcm_voice], q->state_counter / 3);
		}
	}
	for (int i = 16; i < 19; i++) {
		int32_t v = (int32_t)q->voice_output[i];

		if (v != 0) {
			dry_l -= v * (int32_t)q->pan_dry_l[i];
			wet_l -= v * (int32_t)q->pan_wet_l[i];
			dry_r -= v * (int32_t)q->pan_dry_r[i];
			wet_r -= v * (int32_t)q->pan_wet_r[i];
		}
	}
	echo_output = qsound_echo_apply(&q->echo, echo_input);
	dry_l += (int32_t)echo_output << 14;
	wet_r += (int32_t)echo_output << 14;
	for (int ch = 0; ch < 2; ch++) {
		int32_t dry = (ch == 0) ? dry_l : dry_r;
		int32_t wet = (ch == 0) ? wet_l : wet_r;
		int32_t output;

		dry = qsound_clamp32(dry, -0x1fffffff, 0x1fffffff) * 4;
		wet = qsound_clamp32(wet, -0x1fffffff, 0x1fffffff) * 4;
		wet = qsound_fir_apply(&q->filter[ch], (int16_t)(wet >> 16));
		if (mode2) {
			dry = qsound_fir_apply(&q->alt_filter[ch], (int16_t)(dry >> 16));
		}
		output = qsound_delay_apply(&q->wet[ch], wet) + qsound_delay_apply(&q->dry[ch], dry);
		output = (output + 0x2000) & ~0x3fff;
		q->out[ch] = (int16_t)qsound_clamp32(output >> 14, -0x7fff, 0x7fff);
		if (q->delay_update) {
			qsound_delay_update(&q->wet[ch]);
			qsound_delay_update(&q->dry[ch]);
		}
	}
	q->delay_update = 0;
	q->state_counter++;
	if (q->state_counter > 5) {
		q->state_counter = 0;
		q->state = q->next_state;
	}
}

void qsound_update_sample(QSound* q) {
	switch (q->state) {
		case QS_STATE_REFRESH1:
			qsound_refresh_filter_1(q);
			break;
		case QS_STATE_REFRESH2:
			qsound_refresh_filter_2(q);
			break;
		case QS_STATE_NORMAL1:
			qsound_state_normal1(q);
			break;
		case QS_STATE_NORMAL2:
			qsound_state_normal(q);
			break;
		default:
			qsound_state_init(q);
			break;
	}
}
