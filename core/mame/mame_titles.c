#include "mame.h"

#include <stddef.h>
#include <string.h>

#define MAME_XML_TITLE_MAX 160

extern unsigned char mame_xml[];
extern unsigned int size_mame_xml;

typedef struct
{
	const char* set;
	const char* title;
} mame_title_entry_t;

static const mame_title_entry_t mame_fallback_titles[] = {
	{ "dino", "Cadillacs and Dinosaurs (World 930201)" },
	{ "dinou", "Cadillacs and Dinosaurs (USA 930201)" },
	{ "dinoa", "Cadillacs and Dinosaurs (Asia TW 930223)" },
	{ "dinoj", "Cadillacs: Kyouryuu Shin Seiki (Japan 930201)" },
	{ "dinohunt", "Dinosaur Hunter (Chinese bootleg of Cadillacs and Dinosaurs)" },
	{ "punishrj", "The Punisher (Japan 930422)" },
	{ "punishru", "The Punisher (USA 930422)" },
	{ "punishrh", "The Punisher (Hispanic 930422)" },
	{ "slammasu", "Saturday Night Slam Masters (USA 930713)" },
};

static char mame_xml_title[MAME_XML_TITLE_MAX];

static char mame_ascii_lower(char c) {
	if ((c >= 'A') && (c <= 'Z')) {
		return (char)(c - 'A' + 'a');
	}
	return c;
}

static int mame_names_equal(const char* a, const char* b) {
	if ((a == NULL) || (b == NULL)) {
		return 0;
	}
	while ((*a != '\0') && (*b != '\0')) {
		if (mame_ascii_lower(*a) != mame_ascii_lower(*b)) {
			return 0;
		}
		a++;
		b++;
	}
	return (*a == '\0') && (*b == '\0');
}

static const unsigned char* mame_xml_find_bytes(const unsigned char* begin, const unsigned char* end, const char* needle) {
	size_t needle_length = strlen(needle);

	if ((needle_length == 0) || (begin == NULL) || (end == NULL) || (begin > end)) {
		return NULL;
	}
	for (const unsigned char* p = begin; (size_t)(end - p) >= needle_length; p++) {
		if ((*p == (unsigned char)needle[0]) && (memcmp(p, needle, needle_length) == 0)) {
			return p;
		}
	}
	return NULL;
}

static int mame_xml_hex_value(char c) {
	if ((c >= '0') && (c <= '9')) {
		return c - '0';
	}
	if ((c >= 'a') && (c <= 'f')) {
		return c - 'a' + 10;
	}
	if ((c >= 'A') && (c <= 'F')) {
		return c - 'A' + 10;
	}
	return -1;
}

static int mame_xml_decode_entity(const unsigned char* start, const unsigned char* end, char* out) {
	size_t length = (size_t)(end - start);

	if ((length == 3u) && (memcmp(start, "amp", 3u) == 0)) {
		*out = '&';
		return 1;
	}
	if ((length == 2u) && (memcmp(start, "lt", 2u) == 0)) {
		*out = '<';
		return 1;
	}
	if ((length == 2u) && (memcmp(start, "gt", 2u) == 0)) {
		*out = '>';
		return 1;
	}
	if ((length == 4u) && (memcmp(start, "quot", 4u) == 0)) {
		*out = '"';
		return 1;
	}
	if ((length == 4u) && (memcmp(start, "apos", 4u) == 0)) {
		*out = '\'';
		return 1;
	}
	if ((length >= 2u) && (start[0] == '#')) {
		unsigned int value = 0;
		size_t i = 1u;

		if (((start[1] == 'x') || (start[1] == 'X')) && (length > 2u)) {
			i = 2u;
			while (i < length) {
				int digit = mame_xml_hex_value((char)start[i++]);

				if (digit < 0) {
					return 0;
				}
				value = (value << 4) | (unsigned int)digit;
			}
		} else {
			while (i < length) {
				char c = (char)start[i++];

				if ((c < '0') || (c > '9')) {
					return 0;
				}
				value = value * 10u + (unsigned int)(c - '0');
			}
		}
		if (value <= 0x7Fu) {
			*out = (char)value;
			return 1;
		}
	}
	return 0;
}

static int mame_xml_decode_value(const unsigned char* src, const unsigned char* end, char* out, size_t out_size) {
	size_t length = 0;

	if ((out == NULL) || (out_size == 0u)) {
		return 0;
	}
	while (src < end) {
		char c = (char)*src++;

		if (c == '&') {
			const unsigned char* entity_end = src;
			char decoded;

			while ((entity_end < end) && (*entity_end != ';') && ((size_t)(entity_end - src) < 12u)) {
				entity_end++;
			}
			if ((entity_end < end) && (*entity_end == ';') && mame_xml_decode_entity(src, entity_end, &decoded)) {
				if ((length + 1u) < out_size) {
					out[length++] = decoded;
				}
				src = entity_end + 1;
				continue;
			}
		}
		if ((length + 1u) < out_size) {
			out[length++] = c;
		}
	}
	out[length] = '\0';
	return 1;
}

static int mame_xml_get_attribute(const unsigned char* tag, const unsigned char* tag_end, const char* key, char* out, size_t out_size) {
	size_t key_length = strlen(key);
	const unsigned char* p = tag;

	while (p < tag_end) {
		const unsigned char* name;
		const unsigned char* value_start;
		const unsigned char* value_end;
		size_t name_length;
		char quote;

		while ((p < tag_end) && ((*p == ' ') || (*p == '\t') || (*p == '\r') || (*p == '\n') || (*p == '/'))) {
			p++;
		}
		if (p >= tag_end) {
			break;
		}
		name = p;
		while ((p < tag_end) && (*p != '=') && (*p != ' ') && (*p != '\t') && (*p != '\r') && (*p != '\n') && (*p != '/')) {
			p++;
		}
		name_length = (size_t)(p - name);
		while ((p < tag_end) && ((*p == ' ') || (*p == '\t') || (*p == '\r') || (*p == '\n'))) {
			p++;
		}
		if ((p >= tag_end) || (*p != '=')) {
			while ((p < tag_end) && (*p != ' ') && (*p != '\t') && (*p != '\r') && (*p != '\n')) {
				p++;
			}
			continue;
		}
		p++;
		while ((p < tag_end) && ((*p == ' ') || (*p == '\t') || (*p == '\r') || (*p == '\n'))) {
			p++;
		}
		if ((p >= tag_end) || ((*p != '"') && (*p != '\''))) {
			continue;
		}
		quote = (char)*p++;
		value_start = p;
		while ((p < tag_end) && ((char)*p != quote)) {
			p++;
		}
		value_end = p;
		if (p < tag_end) {
			p++;
		}
		if ((name_length == key_length) && (memcmp(name, key, key_length) == 0)) {
			return mame_xml_decode_value(value_start, value_end, out, out_size);
		}
	}
	return 0;
}

static const char* mame_xml_lookup(const char* rom_name) {
	const unsigned char* p = mame_xml;
	const unsigned char* end = mame_xml + size_mame_xml;

	if ((p == NULL) || (size_mame_xml == 0u)) {
		return NULL;
	}
	while ((p = mame_xml_find_bytes(p, end, "<machine")) != NULL) {
		const unsigned char* tag = p + 8;
		const unsigned char* tag_end;
		char set_name[64];
		unsigned char delimiter = (tag < end) ? *tag : 0;

		if ((delimiter != ' ') && (delimiter != '\t') && (delimiter != '\r') && (delimiter != '\n') && (delimiter != '/') && (delimiter != '>')) {
			p = tag;
			continue;
		}
		tag_end = mame_xml_find_bytes(tag, end, ">");
		if (tag_end == NULL) {
			break;
		}
		if (mame_xml_get_attribute(tag, tag_end, "name", set_name, sizeof(set_name)) && mame_names_equal(set_name, rom_name)) {
			if (mame_xml_get_attribute(tag, tag_end, "description", mame_xml_title, sizeof(mame_xml_title))) {
				return mame_xml_title;
			}
		}
		p = tag_end + 1;
	}
	return NULL;
}

const char* mame_get_game_title(const char* rom_name) {
	const char* title;

	if (rom_name == NULL) {
		return NULL;
	}
	title = mame_xml_lookup(rom_name);
	if (title != NULL) {
		return title;
	}
	for (size_t i = 0; i < (sizeof(mame_fallback_titles) / sizeof(mame_fallback_titles[0])); i++) {
		if (mame_names_equal(rom_name, mame_fallback_titles[i].set)) {
			return mame_fallback_titles[i].title;
		}
	}
	return NULL;
}
