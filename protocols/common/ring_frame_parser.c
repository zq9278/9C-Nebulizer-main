#include "ring_frame_parser.h"

#include <string.h>

void ring_frame_parser_init(struct ring_frame_parser *parser,
			    ring_frame_parser_cb_t callback, void *user_data)
{
	parser->len = 0U;
	parser->expected_len = 0U;
	parser->callback = callback;
	parser->user_data = user_data;
}

static void ring_frame_parser_reset(struct ring_frame_parser *parser)
{
	parser->len = 0U;
	parser->expected_len = 0U;
}

/*
 * 帧头误匹配、超长或 CRC/帧尾失败时，不丢弃缓冲区内已收到的后续字节，
 * 而是在 buffer[1..len-1] 中就地寻找下一个 0xAA 重同步，避免噪声紧跟合法帧时丢包。
 */
static void ring_frame_parser_resync(struct ring_frame_parser *parser)
{
	size_t start = 1U;

	while (start < parser->len) {
		while ((start < parser->len) && (parser->buffer[start] != FRAME_CODEC_PREAMBLE0)) {
			start++;
		}
		if (start >= parser->len) {
			break;
		}

		size_t remain = parser->len - start;
		memmove(parser->buffer, &parser->buffer[start], remain);
		parser->len = remain;
		parser->expected_len = 0U;
		start = 1U;

		if ((parser->len >= 2U) && (parser->buffer[1] != FRAME_CODEC_PREAMBLE1)) {
			continue;
		}
		if (parser->len < 7U) {
			return;
		}

		uint16_t payload_len = (uint16_t)parser->buffer[5] |
				       ((uint16_t)parser->buffer[6] << 8);
		if (payload_len > FRAME_CODEC_MAX_PAYLOAD) {
			continue;
		}
		parser->expected_len = FRAME_CODEC_OVERHEAD + payload_len;
		if (parser->len < parser->expected_len) {
			return;
		}

		struct frame_codec_frame decoded;
		if (frame_codec_decode(parser->buffer, parser->expected_len, &decoded) == 0) {
			size_t consumed = parser->expected_len;
			if (parser->callback != NULL) {
				parser->callback(&decoded, parser->user_data);
			}
			if (parser->len <= consumed) {
				ring_frame_parser_reset(parser);
				return;
			}
			start = consumed;
			continue;
		}
	}

	ring_frame_parser_reset(parser);
}

void ring_frame_parser_feed(struct ring_frame_parser *parser,
			    const uint8_t *data, size_t len)
{
	for (size_t i = 0U; i < len; ++i) {
		uint8_t byte = data[i];

		if ((parser->len == 0U) && (byte != FRAME_CODEC_PREAMBLE0)) {
			continue;
		}

		if ((parser->len == 1U) && (byte != FRAME_CODEC_PREAMBLE1)) {
			parser->len = (byte == FRAME_CODEC_PREAMBLE0) ? 1U : 0U;
			parser->buffer[0] = FRAME_CODEC_PREAMBLE0;
			continue;
		}

		if (parser->len >= sizeof(parser->buffer)) {
			ring_frame_parser_resync(parser);
			if (parser->len >= sizeof(parser->buffer)) {
				ring_frame_parser_reset(parser);
			}
		}

		if ((parser->len == 0U) && (byte != FRAME_CODEC_PREAMBLE0)) {
			continue;
		}
		if ((parser->len == 1U) && (byte != FRAME_CODEC_PREAMBLE1)) {
			parser->len = (byte == FRAME_CODEC_PREAMBLE0) ? 1U : 0U;
			parser->buffer[0] = FRAME_CODEC_PREAMBLE0;
			continue;
		}

		parser->buffer[parser->len++] = byte;

		if (parser->len == 7U) {
			uint16_t payload_len = (uint16_t)parser->buffer[5] |
					       ((uint16_t)parser->buffer[6] << 8);
			if (payload_len > FRAME_CODEC_MAX_PAYLOAD) {
				ring_frame_parser_resync(parser);
				continue;
			}

			parser->expected_len = FRAME_CODEC_OVERHEAD + payload_len;
		}

		if ((parser->expected_len > 0U) && (parser->len == parser->expected_len)) {
			struct frame_codec_frame decoded;

			if (frame_codec_decode(parser->buffer, parser->len, &decoded) == 0) {
				if (parser->callback != NULL) {
					parser->callback(&decoded, parser->user_data);
				}
				ring_frame_parser_reset(parser);
			} else {
				ring_frame_parser_resync(parser);
			}
		}
	}
}
