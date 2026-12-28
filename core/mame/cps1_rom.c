#include "cps1.h"

#include <stdlib.h>
#include <string.h>

typedef struct
{
	uint32_t crc;
	uint32_t offset;
	uint32_t size;
	uint8_t kind;
} cps1_rom_action_t;

enum {
	CPS1_ROM_MAIN_WORD = 0,
	CPS1_ROM_MAIN_BYTE,
	CPS1_ROM_GFX,
	CPS1_ROM_SOUND,
	CPS1_ROM_SAMPLE
};

typedef struct
{
	const char* name;
	const char* parent;
	const Cps1MachineConfig* config;
	uint16_t entry_offset;
	uint16_t entry_count;
} cps1_rom_set_t;

/* CPS-B-21 battery configurations and B-board gfx PAL limits (MAME cps1_v.cpp). */
static const Cps1MachineConfig cps1_config_dino_qs2 = {
	.cpsb_addr = -1,
	.cpsb_value = -1,
	.mult_factor1 = -1,
	.mult_factor2 = -1,
	.mult_result_lo = -1,
	.mult_result_hi = -1,
	.layer_control = 0x0a,
	.priority = { 0x0c, 0x0e, 0x00, 0x02 },
	.palette_control = 0x04,
	.layer_enable_mask = { 0x16, 0x16, 0x16, 0x00, 0x00 },
	.kabuki_id = CPS1_KABUKI_DINO,
	.sprite_max_code = 0x8000,
	.layer2_max_code = 0x8000,
	.layer3_max_code = 0x2000
};

static const Cps1MachineConfig cps1_config_wof_qs1 = {
	.cpsb_addr = -1,
	.cpsb_value = -1,
	.mult_factor1 = -1,
	.mult_factor2 = -1,
	.mult_result_lo = -1,
	.mult_result_hi = -1,
	.layer_control = 0x22,
	.priority = { 0x24, 0x26, 0x28, 0x2a },
	.palette_control = 0x2c,
	.layer_enable_mask = { 0x10, 0x08, 0x04, 0x00, 0x00 },
	.kabuki_id = CPS1_KABUKI_WOF,
	.sprite_max_code = 0x8000,
	.layer2_max_code = 0x8000,
	.layer3_max_code = 0x2000
};

static const Cps1MachineConfig cps1_config_wof_def = {
	.cpsb_addr = 0x32,
	.cpsb_value = -1,
	.mult_factor1 = 0x00,
	.mult_factor2 = 0x02,
	.mult_result_lo = 0x04,
	.mult_result_hi = 0x06,
	.layer_control = 0x26,
	.priority = { 0x28, 0x2a, 0x2c, 0x2e },
	.palette_control = 0x30,
	.layer_enable_mask = { 0x02, 0x04, 0x08, 0x30, 0x30 },
	.kabuki_id = CPS1_KABUKI_WOF,
	.sprite_max_code = 0x8000,
	.layer2_max_code = 0x8000,
	.layer3_max_code = 0x2000
};

static const Cps1MachineConfig cps1_config_pun_qs3 = {
	.cpsb_addr = 0x0e,
	.cpsb_value = 0x0c00,
	.mult_factor1 = -1,
	.mult_factor2 = -1,
	.mult_result_lo = -1,
	.mult_result_hi = -1,
	.layer_control = 0x12,
	.priority = { 0x14, 0x16, 0x08, 0x0a },
	.palette_control = 0x0c,
	.layer_enable_mask = { 0x04, 0x02, 0x20, 0x00, 0x00 },
	.kabuki_id = CPS1_KABUKI_PUNISHER,
	.sprite_max_code = 0x8000,
	.layer2_max_code = 0x8000,
	.layer3_max_code = 0x2000
};

static const Cps1MachineConfig cps1_config_slam_qs4 = {
	.cpsb_addr = 0x2e,
	.cpsb_value = 0x0c01,
	.mult_factor1 = -1,
	.mult_factor2 = -1,
	.mult_result_lo = -1,
	.mult_result_hi = -1,
	.layer_control = 0x16,
	.priority = { 0x00, 0x02, 0x28, 0x2a },
	.palette_control = 0x2c,
	.layer_enable_mask = { 0x04, 0x08, 0x10, 0x00, 0x00 },
	.kabuki_id = CPS1_KABUKI_SLAMMAST,
	.sprite_max_code = 0xc000,
	.layer2_max_code = 0xc000,
	.layer3_max_code = 0x3000
};

static const Cps1MachineConfig cps1_config_mbrd_qs5 = {
	.cpsb_addr = 0x1e,
	.cpsb_value = 0x0c02,
	.mult_factor1 = -1,
	.mult_factor2 = -1,
	.mult_result_lo = -1,
	.mult_result_hi = -1,
	.layer_control = 0x2a,
	.priority = { 0x2c, 0x2e, 0x30, 0x32 },
	.palette_control = 0x1c,
	.layer_enable_mask = { 0x04, 0x08, 0x10, 0x00, 0x00 },
	.kabuki_id = CPS1_KABUKI_SLAMMAST,
	.sprite_max_code = 0xc000,
	.layer2_max_code = 0xc000,
	.layer3_max_code = 0x3000
};

static const cps1_rom_action_t cps1_rom_actions[] = {
	{ 0x0122720Bu, 0x000002u, 0x80000u, CPS1_ROM_GFX },
	{ 0x041E49BAu, 0x300000u, 0x80000u, CPS1_ROM_SAMPLE },
	{ 0x04C5ACBDu, 0x200002u, 0x80000u, CPS1_ROM_GFX },
	{ 0x058D3659u, 0x000001u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0x0630C3CEu, 0x000000u, 0x80000u, CPS1_ROM_SAMPLE },
	{ 0x085F47F0u, 0x040001u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0x08E32E56u, 0x0C0001u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0x09C8FC2Du, 0x000004u, 0x80000u, CPS1_ROM_GFX },
	{ 0x0D06036Au, 0x000000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0x0D708505u, 0x000000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0x0D9CB9BFu, 0x000000u, 0x80000u, CPS1_ROM_GFX },
	{ 0x0DD44491u, 0x100000u, 0x80000u, CPS1_ROM_SAMPLE },
	{ 0x0F434414u, 0x080000u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0x11FB2ED1u, 0x000000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0x1ABD14D6u, 0x200004u, 0x80000u, CPS1_ROM_GFX },
	{ 0x1CFECAD7u, 0x080000u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0x1E534CA5u, 0x080000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0x1EB9841Du, 0x000006u, 0x80000u, CPS1_ROM_GFX },
	{ 0x20F55CA9u, 0x080000u, 0x80000u, CPS1_ROM_SAMPLE },
	{ 0x211B4B15u, 0x200006u, 0x80000u, CPS1_ROM_GFX },
	{ 0x224F0062u, 0x000000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0x22BFB7A3u, 0x200002u, 0x80000u, CPS1_ROM_GFX },
	{ 0x23FE10F6u, 0x000002u, 0x80000u, CPS1_ROM_GFX },
	{ 0x2618D5E1u, 0x080001u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0x291F0F0Bu, 0x200000u, 0x80000u, CPS1_ROM_GFX },
	{ 0x29B89C12u, 0x000000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0x2C67821Du, 0x180000u, 0x80000u, CPS1_ROM_SAMPLE },
	{ 0x2C9F70B5u, 0x040001u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0x2E024628u, 0x000000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0x2F273FFCu, 0x100000u, 0x80000u, CPS1_ROM_SAMPLE },
	{ 0x2FFBFEA8u, 0x000004u, 0x80000u, CPS1_ROM_GFX },
	{ 0x31FD8726u, 0x000000u, 0x80000u, CPS1_ROM_SAMPLE },
	{ 0x354F9C21u, 0x080000u, 0x80000u, CPS1_ROM_SAMPLE },
	{ 0x36642E88u, 0x180000u, 0x80000u, CPS1_ROM_SAMPLE },
	{ 0x37108E7Bu, 0x040001u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0x389A99D2u, 0x000000u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0x3EB181C3u, 0x040000u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0x3EDEB949u, 0x200002u, 0x80000u, CPS1_ROM_GFX },
	{ 0x3F52D5E5u, 0x0C0001u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0x4086F534u, 0x040000u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0x41468E06u, 0x000000u, 0x80000u, CPS1_ROM_GFX },
	{ 0x45227027u, 0x000002u, 0x80000u, CPS1_ROM_GFX },
	{ 0x470BEFEEu, 0x200000u, 0x80000u, CPS1_ROM_GFX },
	{ 0x479B3F24u, 0x080000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0x49FF4446u, 0x000000u, 0x20000u, CPS1_ROM_SOUND },
	{ 0x506B9DC9u, 0x200000u, 0x80000u, CPS1_ROM_GFX },
	{ 0x52DCE1CAu, 0x0C0001u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0x5394057Au, 0x000000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0x579F4FD3u, 0x040000u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0x58066BA8u, 0x200002u, 0x80000u, CPS1_ROM_GFX },
	{ 0x59FE702Au, 0x380000u, 0x80000u, CPS1_ROM_SAMPLE },
	{ 0x5C5B1F20u, 0x080001u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0x5F3ECE96u, 0x000000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0x605FDB0Bu, 0x000000u, 0x20000u, CPS1_ROM_SOUND },
	{ 0x608C17E3u, 0x080000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0x60927775u, 0x000000u, 0x80000u, CPS1_ROM_SAMPLE },
	{ 0x60DA42C8u, 0x000006u, 0x80000u, CPS1_ROM_GFX },
	{ 0x611268CFu, 0x000000u, 0x80000u, CPS1_ROM_SAMPLE },
	{ 0x61C960A1u, 0x040000u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0x637FF38Fu, 0x000006u, 0x80000u, CPS1_ROM_GFX },
	{ 0x64FA58D4u, 0x000004u, 0x80000u, CPS1_ROM_GFX },
	{ 0x66D23DE2u, 0x100000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0x68FB06ACu, 0x000001u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0x690C026Au, 0x100000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0x6AD2BB83u, 0x000000u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0x6B2FDA52u, 0x000000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0x6C40F603u, 0x000002u, 0x80000u, CPS1_ROM_GFX },
	{ 0x724FDFDAu, 0x0C0000u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0x72B7451Cu, 0x000000u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0x74B04329u, 0x100000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0x770F4C47u, 0x080000u, 0x80000u, CPS1_ROM_SAMPLE },
	{ 0x779CF901u, 0x0C0001u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0x77B7CCABu, 0x000000u, 0x80000u, CPS1_ROM_GFX },
	{ 0x7838487Cu, 0x100000u, 0x80000u, CPS1_ROM_SAMPLE },
	{ 0x78D4C298u, 0x040001u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0x7C2543CDu, 0x000000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0x8320E501u, 0x000001u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0x8AFFA5A9u, 0x100000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0x8DA4F917u, 0x000000u, 0x80000u, CPS1_ROM_GFX },
	{ 0x8F02F436u, 0x200006u, 0x80000u, CPS1_ROM_GFX },
	{ 0x8F4E585Eu, 0x000000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0x8FB94743u, 0x400004u, 0x80000u, CPS1_ROM_GFX },
	{ 0x900AD4CDu, 0x080000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0x9236D121u, 0x000000u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0x9278AA12u, 0x080000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0x95D5E729u, 0x080000u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0x97976FF5u, 0x400000u, 0x80000u, CPS1_ROM_GFX },
	{ 0x980A9EEFu, 0x080000u, 0x80000u, CPS1_ROM_SAMPLE },
	{ 0x9B215A68u, 0x000000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0x9BDB6B11u, 0x0C0000u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0xA036DC16u, 0x000001u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0xA0D8DE29u, 0x080000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0xA50D3FD4u, 0x0C0000u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0xA53B1C81u, 0x000000u, 0x80000u, CPS1_ROM_GFX },
	{ 0xA544F4CCu, 0x200004u, 0x80000u, CPS1_ROM_GFX },
	{ 0xAB66E087u, 0x180000u, 0x80000u, CPS1_ROM_SAMPLE },
	{ 0xACD38478u, 0x080000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0xAEB557B0u, 0x180000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0xAFF8C2FBu, 0x200002u, 0x80000u, CPS1_ROM_GFX },
	{ 0xB1C7CBCBu, 0x080001u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0xB27948E3u, 0x200006u, 0x80000u, CPS1_ROM_GFX },
	{ 0xB350A840u, 0x400002u, 0x80000u, CPS1_ROM_GFX },
	{ 0xB732345Du, 0x080001u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0xB74B09ACu, 0x080000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0xB76C70E9u, 0x200004u, 0x80000u, CPS1_ROM_GFX },
	{ 0xB77102E2u, 0x0C0000u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0xB8B2139Bu, 0x180000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0xBDF921C1u, 0x080001u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0xBED42F03u, 0x180000u, 0x80000u, CPS1_ROM_SAMPLE },
	{ 0xBEFF31CFu, 0x000001u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0xBFCF6F52u, 0x100000u, 0x80000u, CPS1_ROM_SAMPLE },
	{ 0xC20895A5u, 0x080000u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0xC51ACC94u, 0x0C0000u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0xC54EA839u, 0x200000u, 0x80000u, CPS1_ROM_GFX },
	{ 0xC5CA2460u, 0x000004u, 0x80000u, CPS1_ROM_GFX },
	{ 0xC789FEF2u, 0x200000u, 0x80000u, CPS1_ROM_SAMPLE },
	{ 0xC9143E75u, 0x000006u, 0x80000u, CPS1_ROM_GFX },
	{ 0xC9183A0Du, 0x000000u, 0x20000u, CPS1_ROM_SOUND },
	{ 0xCB866C2Fu, 0x000004u, 0x80000u, CPS1_ROM_GFX },
	{ 0xD19F981Eu, 0x080000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0xD4A19A02u, 0x200006u, 0x80000u, CPS1_ROM_GFX },
	{ 0xD5007B05u, 0x100000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0xD6FA76D1u, 0x000000u, 0x20000u, CPS1_ROM_SOUND },
	{ 0xD706568Eu, 0x200004u, 0x80000u, CPS1_ROM_GFX },
	{ 0xDA810D5Fu, 0x400006u, 0x80000u, CPS1_ROM_GFX },
	{ 0xE01036BCu, 0x080000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0xE21A03C4u, 0x000000u, 0x20000u, CPS1_ROM_SOUND },
	{ 0xE349551Cu, 0x000006u, 0x80000u, CPS1_ROM_GFX },
	{ 0xE4A44D53u, 0x200000u, 0x80000u, CPS1_ROM_GFX },
	{ 0xE60C9556u, 0x200006u, 0x80000u, CPS1_ROM_GFX },
	{ 0xE7599AC4u, 0x200004u, 0x80000u, CPS1_ROM_GFX },
	{ 0xEC037BCEu, 0x0C0001u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0xECB81B61u, 0x280000u, 0x80000u, CPS1_ROM_SAMPLE },
	{ 0xF453AA9Eu, 0x000002u, 0x80000u, CPS1_ROM_GFX },
	{ 0xF477F7A0u, 0x000000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0xF5AF4774u, 0x080000u, 0x80000u, CPS1_ROM_MAIN_WORD },
	{ 0xFAA14841u, 0x080000u, 0x20000u, CPS1_ROM_MAIN_BYTE },
	{ 0xFC848AF5u, 0x180000u, 0x80000u, CPS1_ROM_MAIN_WORD },
};

static const uint16_t cps1_rom_set_entries[] = {
	7,
	19,
	21,
	26,
	29,
	42,
	53,
	55,
	59,
	61,
	66,
	70,
	78,
	80,
	84,
	130,
	7,
	19,
	21,
	26,
	29,
	42,
	53,
	55,
	59,
	61,
	66,
	70,
	75,
	78,
	119,
	130,
	7,
	16,
	19,
	21,
	26,
	29,
	42,
	53,
	55,
	59,
	66,
	69,
	70,
	78,
	130,
	134,
	7,
	19,
	21,
	26,
	29,
	42,
	52,
	53,
	55,
	59,
	61,
	66,
	70,
	78,
	91,
	130,
	9,
	10,
	14,
	18,
	24,
	33,
	37,
	41,
	54,
	57,
	100,
	110,
	114,
	117,
	127,
	10,
	13,
	14,
	18,
	24,
	33,
	37,
	41,
	43,
	57,
	100,
	110,
	114,
	117,
	127,
	10,
	14,
	18,
	24,
	25,
	33,
	37,
	41,
	57,
	100,
	110,
	114,
	117,
	127,
	135,
	10,
	14,
	18,
	24,
	28,
	33,
	37,
	41,
	57,
	82,
	100,
	110,
	114,
	117,
	127,
	10,
	18,
	33,
	41,
	49,
	57,
	88,
	103,
	110,
	114,
	117,
	120,
	123,
	127,
	128,
	0,
	2,
	11,
	12,
	31,
	34,
	35,
	36,
	44,
	56,
	60,
	62,
	72,
	77,
	79,
	87,
	94,
	102,
	105,
	108,
	113,
	131,
	0,
	2,
	11,
	15,
	31,
	44,
	46,
	56,
	58,
	60,
	72,
	74,
	76,
	77,
	79,
	83,
	87,
	94,
	107,
	108,
	112,
	113,
	0,
	2,
	3,
	11,
	27,
	31,
	44,
	48,
	51,
	56,
	60,
	64,
	67,
	71,
	72,
	77,
	79,
	87,
	94,
	108,
	113,
	136,
	0,
	2,
	11,
	31,
	44,
	56,
	60,
	65,
	72,
	77,
	79,
	87,
	94,
	108,
	113,
	125,
	1,
	4,
	6,
	17,
	30,
	32,
	40,
	45,
	47,
	50,
	73,
	81,
	85,
	86,
	92,
	95,
	97,
	98,
	99,
	101,
	104,
	115,
	121,
	124,
	126,
	129,
	132,
	133,
	1,
	4,
	6,
	17,
	20,
	30,
	32,
	40,
	45,
	50,
	73,
	81,
	85,
	86,
	92,
	95,
	98,
	99,
	101,
	104,
	115,
	121,
	124,
	126,
	129,
	132,
	133,
	137,
	1,
	4,
	8,
	22,
	32,
	45,
	50,
	73,
	81,
	86,
	93,
	95,
	96,
	97,
	98,
	101,
	104,
	115,
	116,
	118,
	121,
	124,
	126,
	129,
	132,
	1,
	4,
	5,
	17,
	23,
	30,
	32,
	38,
	39,
	40,
	45,
	50,
	63,
	68,
	73,
	81,
	86,
	89,
	90,
	95,
	98,
	101,
	104,
	106,
	111,
	115,
	122,
	124,
	129,
	132,
	133,
	1,
	4,
	5,
	22,
	23,
	32,
	38,
	39,
	45,
	50,
	63,
	68,
	73,
	81,
	86,
	89,
	93,
	95,
	98,
	101,
	104,
	106,
	109,
	111,
	115,
	116,
	118,
	124,
	126,
	129,
	132,
};

typedef struct
{
	const char* alias;
	const char* set;
} cps1_rom_alias_t;

static const cps1_rom_alias_t cps1_rom_name_aliases[] = {
	{ "punishrj", "punisherj" },
	{ "punishru", "punisheru" },
	{ "punishrh", "punisherh" },
	{ "slammasu", "slammastu" },
};

typedef struct
{
	uint32_t crc;
	uint16_t action;
} cps1_rom_crc_alias_t;

static const cps1_rom_crc_alias_t cps1_rom_crc_aliases[] = {
	/* Alternate USA cdu_22a dump still distributed in older ROM collections. */
	{ 0xFAB740A9u, 119 }
};

static const cps1_rom_set_t cps1_rom_sets[] = {
	{ "dino", NULL, &cps1_config_dino_qs2, 0, 16 },
	{ "dinou", "dino", &cps1_config_dino_qs2, 16, 16 },
	{ "dinoa", "dino", &cps1_config_dino_qs2, 32, 16 },
	{ "dinoj", "dino", &cps1_config_dino_qs2, 48, 16 },
	{ "wof", NULL, &cps1_config_wof_qs1, 64, 15 },
	{ "wofr1", "wof", &cps1_config_wof_def, 79, 15 },
	{ "wofu", "wof", &cps1_config_wof_qs1, 94, 15 },
	{ "wofa", "wof", &cps1_config_wof_def, 109, 15 },
	{ "wofj", "wof", &cps1_config_wof_qs1, 124, 15 },
	{ "punisher", NULL, &cps1_config_pun_qs3, 139, 22 },
	{ "punisheru", "punisher", &cps1_config_pun_qs3, 161, 22 },
	{ "punisherh", "punisher", &cps1_config_pun_qs3, 183, 22 },
	{ "punisherj", "punisher", &cps1_config_pun_qs3, 205, 16 },
	{ "slammast", NULL, &cps1_config_slam_qs4, 221, 28 },
	{ "slammastu", "slammast", &cps1_config_slam_qs4, 249, 28 },
	{ "mbomberj", "slammast", &cps1_config_slam_qs4, 277, 25 },
	{ "mbombrd", NULL, &cps1_config_mbrd_qs5, 302, 31 },
	{ "mbombrdj", "mbombrd", &cps1_config_mbrd_qs5, 333, 31 },
};

static uint8_t cps1_rom_found[sizeof(cps1_rom_actions) / sizeof(cps1_rom_actions[0])];
static int cps1_gfx_decoded;
static const cps1_rom_set_t* cps1_selected_set;
static char cps1_target_set[32];

uint32_t cps1_crc32(const uint8_t* data, uint32_t size) {
	uint32_t crc = 0xFFFFFFFFu;

	for (uint32_t i = 0; i < size; i++) {
		crc ^= data[i];
		for (int bit = 0; bit < 8; bit++) {
			crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t) - (int32_t)(crc & 1u));
		}
	}
	return crc ^ 0xFFFFFFFFu;
}

static int cps1_name_equal(const char* a, const char* b) {
	char ca;
	char cb;

	if ((a == NULL) || (b == NULL)) {
		return 0;
	}
	while (1) {
		ca = *a++;
		cb = *b++;
		if ((ca >= 'A') && (ca <= 'Z')) {
			ca = (char)(ca - 'A' + 'a');
		}
		if ((cb >= 'A') && (cb <= 'Z')) {
			cb = (char)(cb - 'A' + 'a');
		}
		if (ca != cb) {
			return 0;
		}
		if (ca == '\0') {
			return 1;
		}
	}
}

int cps1_alloc_roms(void) {
	if (g_cps1.main_rom == NULL) {
		g_cps1.main_rom = (uint8_t*)malloc(CPS1_MAIN_ROM_SIZE);
	}
	if (g_cps1.gfx_rom == NULL) {
		g_cps1.gfx_rom = (uint8_t*)malloc(CPS1_GFX_SIZE);
	}
	if (g_cps1.sound_rom == NULL) {
		g_cps1.sound_rom = (uint8_t*)malloc(CPS1_SOUND_ROM_SIZE);
	}
	if (g_cps1.sound_raw == NULL) {
		g_cps1.sound_raw = (uint8_t*)malloc(CPS1_Z80_OPCODE_SIZE);
	}
	if (g_cps1.sample_rom == NULL) {
		g_cps1.sample_rom = (uint8_t*)malloc(CPS1_SAMPLE_ROM_SIZE);
	}
	if (g_cps1.sound_opcodes == NULL) {
		g_cps1.sound_opcodes = (uint8_t*)malloc(CPS1_Z80_OPCODE_SIZE);
	}
	if ((g_cps1.main_rom == NULL) || (g_cps1.gfx_rom == NULL) || (g_cps1.sound_rom == NULL) || (g_cps1.sound_raw == NULL) || (g_cps1.sample_rom == NULL) || (g_cps1.sound_opcodes == NULL)) {
		cps1_free_roms();
		return -1;
	}
	g_cps1.main_rom_size = CPS1_MAIN_ROM_SIZE;
	g_cps1.gfx_rom_size = CPS1_GFX_SIZE;
	g_cps1.sound_rom_size = CPS1_SOUND_ROM_SIZE;
	g_cps1.sample_rom_size = CPS1_SAMPLE_ROM_SIZE;
	g_cps1.sound_opcodes_size = CPS1_Z80_OPCODE_SIZE;
	return 0;
}

void cps1_free_roms(void) {
	free(g_cps1.main_rom);
	free(g_cps1.gfx_rom);
	free(g_cps1.sound_rom);
	free(g_cps1.sound_raw);
	free(g_cps1.sample_rom);
	free(g_cps1.sound_opcodes);
	g_cps1.main_rom = NULL;
	g_cps1.gfx_rom = NULL;
	g_cps1.sound_rom = NULL;
	g_cps1.sound_raw = NULL;
	g_cps1.sample_rom = NULL;
	g_cps1.sound_opcodes = NULL;
	g_cps1.main_rom_size = 0;
	g_cps1.gfx_rom_size = 0;
	g_cps1.sound_rom_size = 0;
	g_cps1.sample_rom_size = 0;
	g_cps1.sound_opcodes_size = 0;
	g_cps1.config = NULL;
}

void cps1_romset_begin(void) {
	memset(cps1_rom_found, 0, sizeof(cps1_rom_found));
	cps1_gfx_decoded = 0;
	cps1_selected_set = NULL;
	cps1_target_set[0] = '\0';
	g_cps1.config = NULL;
	if (g_cps1.main_rom != NULL) {
		memset(g_cps1.main_rom, 0xFF, g_cps1.main_rom_size);
	}
	if (g_cps1.gfx_rom != NULL) {
		memset(g_cps1.gfx_rom, 0x00, g_cps1.gfx_rom_size);
	}
	if (g_cps1.sound_rom != NULL) {
		memset(g_cps1.sound_rom, 0x00, g_cps1.sound_rom_size);
	}
	if (g_cps1.sound_raw != NULL) {
		memset(g_cps1.sound_raw, 0x00, CPS1_Z80_OPCODE_SIZE);
	}
	if (g_cps1.sample_rom != NULL) {
		memset(g_cps1.sample_rom, 0x00, g_cps1.sample_rom_size);
	}
	if (g_cps1.sound_opcodes != NULL) {
		memset(g_cps1.sound_opcodes, 0x00, g_cps1.sound_opcodes_size);
	}
}

static const char* cps1_canonical_set_name(const char* set_name) {
	if (set_name == NULL) {
		return NULL;
	}
	for (size_t i = 0; i < (sizeof(cps1_rom_name_aliases) / sizeof(cps1_rom_name_aliases[0])); i++) {
		if (cps1_name_equal(cps1_rom_name_aliases[i].alias, set_name)) {
			return cps1_rom_name_aliases[i].set;
		}
	}
	return set_name;
}

void cps1_romset_set_target(const char* set_name) {
	const char* canonical = cps1_canonical_set_name(set_name);
	size_t i = 0;

	if (canonical != NULL) {
		while ((canonical[i] != '\0') && (i < (sizeof(cps1_target_set) - 1u))) {
			char c = canonical[i];

			if ((c >= 'A') && (c <= 'Z')) {
				c = (char)(c - 'A' + 'a');
			}
			cps1_target_set[i] = c;
			i++;
		}
	}
	cps1_target_set[i] = '\0';
}

const char* cps1_romset_parent(const char* set_name) {
	const char* canonical = cps1_canonical_set_name(set_name);

	if (canonical == NULL) {
		return NULL;
	}
	for (size_t i = 0; i < (sizeof(cps1_rom_sets) / sizeof(cps1_rom_sets[0])); i++) {
		if (cps1_name_equal(cps1_rom_sets[i].name, canonical)) {
			return cps1_rom_sets[i].parent;
		}
	}
	return NULL;
}

static int cps1_grow_gfx(uint32_t required) {
	uint32_t new_size;
	uint8_t* grown;

	if (required <= g_cps1.gfx_rom_size) {
		return 0;
	}
	new_size = (required > CPS1_GFX_SIZE) ? CPS1_GFX_MAX_SIZE : CPS1_GFX_SIZE;
	if (required > new_size) {
		return -1;
	}
	grown = (uint8_t*)malloc(new_size);
	if (grown == NULL) {
		return -1;
	}
	if (g_cps1.gfx_rom_size != 0) {
		memcpy(grown, g_cps1.gfx_rom, g_cps1.gfx_rom_size);
		memset(grown + g_cps1.gfx_rom_size, 0, new_size - g_cps1.gfx_rom_size);
	} else {
		memset(grown, 0, new_size);
	}
	free(g_cps1.gfx_rom);
	g_cps1.gfx_rom = grown;
	g_cps1.gfx_rom_size = new_size;
	return 0;
}

static int cps1_grow_sample(uint32_t required) {
	uint32_t new_size;
	uint8_t* grown;

	if (required <= g_cps1.sample_rom_size) {
		return 0;
	}
	new_size = (required > CPS1_SAMPLE_ROM_SIZE) ? CPS1_SAMPLE_ROM_MAX_SIZE : CPS1_SAMPLE_ROM_SIZE;
	if (required > new_size) {
		return -1;
	}
	grown = (uint8_t*)malloc(new_size);
	if (grown == NULL) {
		return -1;
	}
	if (g_cps1.sample_rom_size != 0) {
		memcpy(grown, g_cps1.sample_rom, g_cps1.sample_rom_size);
		memset(grown + g_cps1.sample_rom_size, 0, new_size - g_cps1.sample_rom_size);
	} else {
		memset(grown, 0, new_size);
	}
	free(g_cps1.sample_rom);
	g_cps1.sample_rom = grown;
	g_cps1.sample_rom_size = new_size;
	return 0;
}

static int cps1_load_main_word(const uint8_t* data, uint32_t size, uint32_t offset) {
	uint32_t i;

	if ((offset > CPS1_MAIN_ROM_SIZE) || (size > (CPS1_MAIN_ROM_SIZE - offset))) {
		return -1;
	}
	/* Main ROM is stored as host-endian 16-bit words: the logical 68k
	 * big-endian byte at address a lives at byte offset (a ^ 1). */
	for (i = 0; i + 1u < size; i += 2u) {
		g_cps1.main_rom[(offset + i) ^ 1u] = data[i + 1u];
		g_cps1.main_rom[(offset + i + 1u) ^ 1u] = data[i];
	}
	if (i < size) {
		g_cps1.main_rom[(offset + i) ^ 1u] = data[i];
	}
	return 0;
}

static int cps1_load_main_byte(const uint8_t* data, uint32_t size, uint32_t offset) {
	if ((size == 0) || (offset >= CPS1_MAIN_ROM_SIZE)) {
		return -1;
	}
	if (((size - 1u) * 2u + offset) >= CPS1_MAIN_ROM_SIZE) {
		return -1;
	}
	/* MAME ROM_LOAD16_BYTE: fill even or odd byte lanes of the 16-bit bus. */
	for (uint32_t i = 0; i < size; i++) {
		g_cps1.main_rom[(offset + i * 2u) ^ 1u] = data[i];
	}
	return 0;
}

static int cps1_load_gfx_rom(const uint8_t* data, uint32_t size, uint32_t offset) {
	uint32_t groups = size / 2u;
	uint32_t required;

	if ((groups == 0) || ((size & 1u) != 0)) {
		return -1;
	}
	required = offset + (groups - 1u) * 8u + 2u;
	if (cps1_grow_gfx(required) != 0) {
		return -1;
	}
	/* MAME ROM_LOAD64_WORD: 16-bit words spaced every 8 bytes. */
	for (uint32_t i = 0; i < groups; i++) {
		uint32_t dst = offset + i * 8u;

		g_cps1.gfx_rom[dst] = data[i * 2u];
		g_cps1.gfx_rom[dst + 1u] = data[i * 2u + 1u];
	}
	return 0;
}

static int cps1_load_sound_rom(const uint8_t* data, uint32_t size) {
	if ((size != 0x20000u) || (g_cps1.sound_rom == NULL) || (g_cps1.sound_rom_size < CPS1_SOUND_ROM_SIZE)) {
		return -1;
	}
	/* MAME ROM_LOAD 0x8000 at 0 + ROM_CONTINUE 0x18000 at 0x10000. */
	memcpy(g_cps1.sound_rom, data, 0x8000u);
	memcpy(g_cps1.sound_rom + 0x10000u, data + 0x8000u, 0x18000u);
	return 0;
}

static int cps1_load_sample_rom(const uint8_t* data, uint32_t size, uint32_t offset) {
	if (cps1_grow_sample(offset + size) != 0) {
		return -1;
	}
	memcpy(g_cps1.sample_rom + offset, data, size);
	return 0;
}

int cps1_romset_add(const uint8_t* data, uint32_t size) {
	const cps1_rom_action_t* matched = NULL;
	uint32_t matched_index = 0;
	uint32_t crc;
	int result;

	if ((data == NULL) || (g_cps1.main_rom == NULL) || (g_cps1.gfx_rom == NULL) || (g_cps1.sound_rom == NULL) || (g_cps1.sample_rom == NULL)) {
		return -1;
	}
	crc = cps1_crc32(data, size);
	for (uint32_t i = 0; i < (uint32_t)(sizeof(cps1_rom_actions) / sizeof(cps1_rom_actions[0])); i++) {
		if (cps1_rom_actions[i].crc == crc) {
			matched = &cps1_rom_actions[i];
			matched_index = i;
			break;
		}
	}
	if (matched == NULL) {
		for (uint32_t i = 0; i < (uint32_t)(sizeof(cps1_rom_crc_aliases) / sizeof(cps1_rom_crc_aliases[0])); i++) {
			if (cps1_rom_crc_aliases[i].crc == crc) {
				matched_index = cps1_rom_crc_aliases[i].action;
				matched = &cps1_rom_actions[matched_index];
				break;
			}
		}
	}
	if (matched == NULL) {
		return 0;
	}
	if (size != matched->size) {
		return -1;
	}
	if (matched->kind == CPS1_ROM_MAIN_WORD) {
		result = cps1_load_main_word(data, size, matched->offset);
	} else if (matched->kind == CPS1_ROM_MAIN_BYTE) {
		result = cps1_load_main_byte(data, size, matched->offset);
	} else if (matched->kind == CPS1_ROM_GFX) {
		result = cps1_load_gfx_rom(data, size, matched->offset);
	} else if (matched->kind == CPS1_ROM_SOUND) {
		result = cps1_load_sound_rom(data, size);
	} else {
		result = cps1_load_sample_rom(data, size, matched->offset);
	}
	if (result != 0) {
		return result;
	}
	cps1_rom_found[matched_index] = 1;
	return 1;
}

static int cps1_action_found(uint16_t action) {
	if (cps1_rom_found[action]) {
		return 1;
	}
	/* Older merged sets use mb_q (d6fa76d1) in place of mb_qa (e21a03c4). */
	if ((action == 126) && cps1_rom_found[122]) {
		return 1;
	}
	return 0;
}

static int cps1_set_complete(const cps1_rom_set_t* set) {
	for (uint16_t i = 0; i < set->entry_count; i++) {
		uint16_t action = cps1_rom_set_entries[set->entry_offset + i];

		if (!cps1_action_found(action)) {
			return 0;
		}
	}
	return 1;
}

static int cps1_set_has_main_found(const cps1_rom_set_t* set) {
	for (uint16_t i = 0; i < set->entry_count; i++) {
		uint16_t action_index = cps1_rom_set_entries[set->entry_offset + i];
		const cps1_rom_action_t* action = &cps1_rom_actions[action_index];

		if (cps1_rom_found[action_index] && ((action->kind == CPS1_ROM_MAIN_WORD) || (action->kind == CPS1_ROM_MAIN_BYTE))) {
			return 1;
		}
	}
	return 0;
}

int cps1_romset_finish(void) {
	const cps1_rom_set_t* selected = NULL;
	const cps1_rom_set_t* target = NULL;
	const uint32_t set_count = (uint32_t)(sizeof(cps1_rom_sets) / sizeof(cps1_rom_sets[0]));

	if (cps1_target_set[0] != '\0') {
		for (uint32_t i = 0; i < set_count; i++) {
			if (cps1_name_equal(cps1_rom_sets[i].name, cps1_target_set)) {
				target = &cps1_rom_sets[i];
				if (cps1_set_complete(target)) {
					selected = target;
				}
				break;
			}
		}
	}
	if ((selected == NULL) && ((target == NULL) || !cps1_set_has_main_found(target))) {
		for (uint32_t i = 0; i < set_count; i++) {
			if (cps1_set_complete(&cps1_rom_sets[i])) {
				selected = &cps1_rom_sets[i];
				break;
			}
		}
	}
	if (selected == NULL) {
		return -1;
	}
	g_cps1.config = selected->config;
	cps1_selected_set = selected;
	if (!cps1_gfx_decoded) {
		cps1_video_decode_gfx_rom();
		cps1_gfx_decoded = 1;
	}
	cps1_qsound_decode_opcodes();
	return 0;
}

const char* cps1_romset_name(void) {
	return (cps1_selected_set != NULL) ? cps1_selected_set->name : NULL;
}

uint32_t cps1_romset_found_count(void) {
	uint32_t count = 0;

	for (size_t i = 0; i < sizeof(cps1_rom_found); i++) {
		count += cps1_rom_found[i];
	}
	return count;
}

uint32_t cps1_romset_required_count(void) {
	if (cps1_selected_set != NULL) {
		return cps1_selected_set->entry_count;
	}
	for (size_t i = 0; i < (sizeof(cps1_rom_sets) / sizeof(cps1_rom_sets[0])); i++) {
		if (cps1_name_equal(cps1_rom_sets[i].name, cps1_target_set)) {
			return cps1_rom_sets[i].entry_count;
		}
	}
	return 0;
}
