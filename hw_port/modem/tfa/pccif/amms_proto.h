/*
 * AMMS replies of the stock MT6768 ATF (tee1.img, bl31 at 0x4ce01000),
 * rebuilt from its disassembly (handle_amms_request 0x4ce13350 and the
 * handlers it jumps to through the table at 0x4ce1ea5c). Pure function, no
 * TF-A headers: the same file is compiled into bl31 and into the host test
 * (tests/test_amms.c).
 *
 * Request and reply are 16 bytes (4 little-endian words) in the PCCIF1
 * channel SRAM (AP_CCIF1 0x1020b100). Request byte 0 = command, byte 1 =
 * sequence id. Every reply starts zeroed, byte 0 = status, byte 1 = 0,
 * byte 2 = the request's sequence id.
 *
 *  cmd stock function (bl31 address)       reply here
 *  1   amms_cmd_init_handler   0x4ce13268  status 0, bytes 4..6 = 03 01 02
 *                                          (identical to stock)
 *  2   amms_cmd_DRDI_free      0x4ce1305c  0xff if a static free was granted
 *      (QUERY_DRDI_STATUS)                 before, else 0 (identical)
 *  3   amms_cmd_MPU_handler    0x4ce12e28  0xfe on bad arguments or an empty
 *                                          64 KiB-aligned range (identical);
 *                                          else 0 WITHOUT programming the EMI
 *                                          MPU region 3/4/5 that stock sets
 *  4   amms_cmd_STATIC_FREE    0x4ce12b84  0xff if already granted; 0 if the
 *                                          aligned range is empty (identical);
 *                                          else 0 and "granted", WITHOUT
 *                                          handing the memory to Linux (stock
 *                                          changes the MPU and raises SPI 305
 *                                          (INTID 337) for its kernel driver)
 *  5,6 (none)                  default     0xfe (identical)
 *  7   DEALLOCATE_POS_BUFFER   0x4ce125f8  0xfe: no POS buffer here (stock
 *  8   ALLOCATE_POS_BUFFER     0x4ce12858  panics when its kernel never set
 *                                          one; with one but of length 0 it
 *                                          answers 0xfe)
 *  9   QUERY_POS_STATUS        0x4ce12a5c  0xff (pos state starts at 1 in
 *                                          stock .data), words 2/3 = POS view
 *                                          address/length = 0 (identical for
 *                                          a kernel that never set them)
 *  other                       default     0xfe (identical)
 */
#ifndef AMMS_PROTO_H
#define AMMS_PROTO_H

#include <stdint.h>

#define AMMS_CMD_INIT			1U
#define AMMS_CMD_QUERY_DRDI_STATUS	2U
#define AMMS_CMD_MPU			3U
#define AMMS_CMD_STATIC_FREE		4U
#define AMMS_CMD_DEALLOCATE_POS_BUFFER	7U
#define AMMS_CMD_ALLOCATE_POS_BUFFER	8U
#define AMMS_CMD_QUERY_POS_STATUS	9U

#define AMMS_ST_OK		0x00U
#define AMMS_ST_INVALID		0xfeU	/* (int8_t)-2 */
#define AMMS_ST_DONE_BEFORE	0xffU	/* (int8_t)-1 */

struct amms_state {
	uint32_t seq;		/* last request's byte 1 */
	uint32_t drdi_freed;	/* a STATIC_FREE was granted */
	uint32_t pos_state;	/* stock .data initial value 1 */
	uint32_t pos_view_addr;	/* never set here */
	uint32_t pos_length;	/* never set here */
};

static inline void amms_state_init(struct amms_state *s)
{
	s->seq = 0U;
	s->drdi_freed = 0U;
	s->pos_state = 1U;
	s->pos_view_addr = 0U;
	s->pos_length = 0U;
}

static inline uint32_t amms_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* 64 KiB alignment exactly as stock: end rounded down, start rounded up */
static inline uint64_t amms_align_up_64k(uint64_t v)
{
	return ((v & 0xffffU) != 0U) ? ((v + 0x10000U) & ~(uint64_t)0xffffU) : v;
}

/* Returns the command byte. rep[] is fully written. */
static inline uint32_t amms_build_reply(struct amms_state *s,
					const uint32_t req[4], uint32_t rep[4])
{
	uint8_t rq[16], rp[16];
	uint32_t i, cmd;

	for (i = 0U; i < 16U; i++) {
		rq[i] = (uint8_t)(req[i / 4U] >> ((i % 4U) * 8U));
		rp[i] = 0U;
	}
	cmd = rq[0];
	s->seq = rq[1];
	rp[2] = rq[1];

	switch (cmd) {
	case AMMS_CMD_INIT:
		rp[0] = AMMS_ST_OK;
		rp[4] = 3U;
		rp[5] = 1U;
		rp[6] = 2U;
		break;
	case AMMS_CMD_QUERY_DRDI_STATUS:
		rp[0] = (s->drdi_freed == 1U) ? AMMS_ST_DONE_BEFORE : AMMS_ST_OK;
		break;
	case AMMS_CMD_MPU: {
		uint32_t per = rq[4], sel = rq[5];
		uint32_t off = amms_le32(&rq[8]), len = amms_le32(&rq[12]);
		uint64_t end, start;

		if (per > 2U || sel > 2U) {
			rp[0] = AMMS_ST_INVALID;
			break;
		}
		end = amms_align_up_64k((uint64_t)(uint32_t)(off + len));
		start = off & 0xffff0000U;
		rp[0] = (end > start) ? AMMS_ST_OK : AMMS_ST_INVALID;
		break;
	}
	case AMMS_CMD_STATIC_FREE: {
		uint32_t off = amms_le32(&rq[4]), len = amms_le32(&rq[8]);
		uint64_t end, start;

		if (s->drdi_freed != 0U) {
			rp[0] = AMMS_ST_DONE_BEFORE;
			break;
		}
		end = (uint64_t)((uint32_t)(off + len) & 0xffff0000U);
		start = amms_align_up_64k((uint64_t)off);
		if (end > start)
			s->drdi_freed = 1U;
		rp[0] = AMMS_ST_OK;
		break;
	}
	case AMMS_CMD_DEALLOCATE_POS_BUFFER:
	case AMMS_CMD_ALLOCATE_POS_BUFFER:
		rp[0] = AMMS_ST_INVALID;
		break;
	case AMMS_CMD_QUERY_POS_STATUS:
		rp[0] = ((uint32_t)(s->pos_state - 1U) <= 1U) ?
			AMMS_ST_DONE_BEFORE : AMMS_ST_OK;
		rp[8] = (uint8_t)s->pos_view_addr;
		rp[9] = (uint8_t)(s->pos_view_addr >> 8);
		rp[10] = (uint8_t)(s->pos_view_addr >> 16);
		rp[11] = (uint8_t)(s->pos_view_addr >> 24);
		rp[12] = (uint8_t)s->pos_length;
		rp[13] = (uint8_t)(s->pos_length >> 8);
		rp[14] = (uint8_t)(s->pos_length >> 16);
		rp[15] = (uint8_t)(s->pos_length >> 24);
		break;
	default:
		rp[0] = AMMS_ST_INVALID;
		break;
	}

	for (i = 0U; i < 4U; i++)
		rep[i] = amms_le32(&rp[i * 4U]);
	return cmd;
}

#endif /* AMMS_PROTO_H */
