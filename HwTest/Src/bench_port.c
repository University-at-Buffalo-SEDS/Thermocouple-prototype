/* Thermocouple Prototype benchmark hooks (SparkCore bench/, docs/benchmarks.md
 * there): the hardware units SparkCore's benchmarks compare against software,
 * GPDMA, the MCU's ADC and the board's frame codec.
 *
 * - crypto: SHA-256 in the HASH unit, CRC-32 in the CRC unit. AES and the
 *   signature check run in software only (no unit on the STM32U535).
 * - dma: GPDMA1 channel 0, memory to memory, polled.
 * - adc: ADC1 converting VREFINT continuously, GPDMA1 channel 1 into the
 *   buffer. The ADC's reference is the VREF+ pin (3V3A); the chip's internal
 *   reference buffer is never enabled (SparkCore's safety rules). Afterwards ADC1 is set back to
 *   CubeMX's single-conversion mode for board_mcu_supply().
 * - frame: the link framing the application uses on USB and SWD
 *   (Common/Src/link_framing.c: header, payload, CRC-32).
 * - storage: not applicable, the board has no SD card.
 * - irq: FMAC's interrupt line, unused on this board. */
#include "hwtest.h"

#include "adc.h"
#include "crc.h"
#include "hash.h"
#include "link_framing.h"
#include "sparkcore/bench.h"
#include "stm32u5xx_ll_adc.h"

#include <string.h>

/* ------------------------------------------------------------------ hardware units */

/* The HASH unit takes at most 64 KiB - 1 per call through the HAL. */
static bool sha256_hw(const uint8_t *data, size_t len, uint8_t digest[32])
{
    if (len > 0xFFFFu) return false;
    return HAL_HASHEx_SHA256_Start(&hhash, (uint8_t *)data, (uint32_t)len, digest, 100u) == HAL_OK;
}

/* The CRC unit set up as CRC-32/IEEE (input bytes and output reflected); the
 * final inversion is done here. Nothing else in this image uses the unit. */
static bool crc32_hw(const uint8_t *data, size_t len, uint32_t *crc)
{
    static bool ready;
    if (!ready) {
        hcrc.Init.DefaultPolynomialUse = DEFAULT_POLYNOMIAL_ENABLE;
        hcrc.Init.DefaultInitValueUse = DEFAULT_INIT_VALUE_ENABLE;
        hcrc.Init.InputDataInversionMode = CRC_INPUTDATA_INVERSION_BYTE;
        hcrc.Init.OutputDataInversionMode = CRC_OUTPUTDATA_INVERSION_ENABLE;
        hcrc.InputDataFormat = CRC_INPUTDATA_FORMAT_BYTES;
        ready = HAL_CRC_Init(&hcrc) == HAL_OK;
        if (!ready) return false;
    }
    *crc = HAL_CRC_Calculate(&hcrc, (uint32_t *)(uintptr_t)data, (uint32_t)len) ^ 0xFFFFFFFFu;
    return true;
}

/* ------------------------------------------------------------------ DMA */

#define DMA_LEN 4096u
static uint32_t s_dma_src[DMA_LEN / 4u], s_dma_dst[DMA_LEN / 4u];

static bool dma_channel(DMA_HandleTypeDef *h, DMA_Channel_TypeDef *channel, uint32_t request, uint32_t direction,
                        uint32_t src_inc, uint32_t src_width, uint32_t dest_width)
{
    __HAL_RCC_GPDMA1_CLK_ENABLE();
    memset(h, 0, sizeof(*h));
    h->Instance = channel;
    h->Init.Request = request;
    h->Init.BlkHWRequest = DMA_BREQ_SINGLE_BURST;
    h->Init.Direction = direction;
    h->Init.SrcInc = src_inc;
    h->Init.DestInc = DMA_DINC_INCREMENTED;
    h->Init.SrcDataWidth = src_width;
    h->Init.DestDataWidth = dest_width;
    h->Init.Priority = DMA_HIGH_PRIORITY;
    h->Init.SrcBurstLength = 1u;
    h->Init.DestBurstLength = 1u;
    h->Init.TransferAllocatedPort = DMA_SRC_ALLOCATED_PORT0 | DMA_DEST_ALLOCATED_PORT0;
    h->Init.TransferEventMode = DMA_TCEM_BLOCK_TRANSFER;
    h->Init.Mode = DMA_NORMAL;
    return HAL_DMA_Init(h) == HAL_OK; /* polled: the channel's interrupt stays off */
}

/* The benchmark calls this in its timed loop, so channel 0 is set up once and
 * kept: nothing else in this image uses GPDMA1, the channel is idle between
 * calls (polled, interrupt off), and the image ends in a reset. */
static bool dma_copy(void *dst, const void *src, size_t len)
{
    static DMA_HandleTypeDef s_dma;
    static bool ready;
    if (len == 0u || len >= 0x10000u) return false; /* GPDMA counts the block in bytes: at most 64 KiB - 1 */
    if (!ready) {
        ready = dma_channel(&s_dma, GPDMA1_Channel0, DMA_REQUEST_SW, DMA_MEMORY_TO_MEMORY, DMA_SINC_INCREMENTED,
                            DMA_SRC_DATAWIDTH_WORD, DMA_DEST_DATAWIDTH_WORD);
        if (!ready) return false;
    }
    if (HAL_DMA_Start(&s_dma, (uint32_t)(uintptr_t)src, (uint32_t)(uintptr_t)dst, (uint32_t)len) != HAL_OK) return false;
    if (HAL_DMA_PollForTransfer(&s_dma, HAL_DMA_FULL_TRANSFER, 100u) == HAL_OK) return true;
    /* Timeout or transfer error: make sure the channel is stopped before the
     * next call (the HAL aborts on a timeout itself; then this is a no-op). */
    if (s_dma.State == HAL_DMA_STATE_BUSY) (void)HAL_DMA_Abort(&s_dma);
    return false;
}

/* ------------------------------------------------------------------ ADC */

/* ADC1 runs from HSI16 (Core/Src/adc.c). VREFINT needs a long sampling time;
 * 814.5 cycles as board_mcu_supply() uses, plus about 17.5 for a 14-bit
 * conversion: about 19.2 kS/s. The benchmark reports the rate it reached. */
#define ADC_CLOCK_HZ 16000000u
#define ADC_CYCLES 832u
#define ADC_RATE_HZ (ADC_CLOCK_HZ / ADC_CYCLES)

static uint32_t adc_capture(uint16_t *buf, uint32_t samples, uint32_t rate_hz)
{
    (void)rate_hz; /* one rate: the ADC converts back to back */
    /* Channel 1 lives only for one capture: set up here, released at the end,
     * so ADC1's DMA request is never left connected. */
    DMA_HandleTypeDef dma;
    if (samples == 0u || samples * 4u >= 0x10000u) return 0u;
    /* ADC1_DR is read as a word and stored as a halfword (the data is
     * right-aligned, the upper half dropped). */
    if (!dma_channel(&dma, GPDMA1_Channel1, GPDMA1_REQUEST_ADC1, DMA_PERIPH_TO_MEMORY, DMA_SINC_FIXED,
                     DMA_SRC_DATAWIDTH_WORD, DMA_DEST_DATAWIDTH_HALFWORD))
        return 0u;
    ADC_ChannelConfTypeDef c = {
        .Channel = ADC_CHANNEL_VREFINT, .Rank = ADC_REGULAR_RANK_1, .SamplingTime = ADC_SAMPLETIME_814CYCLES,
        .SingleDiff = ADC_SINGLE_ENDED, .OffsetNumber = ADC_OFFSET_NONE,
    };
    if (HAL_ADC_ConfigChannel(&hadc1, &c) != HAL_OK) {
        (void)HAL_DMA_DeInit(&dma);
        return 0u;
    }
    memset(buf, 0, samples * sizeof(buf[0]));
    /* No conversion runs here (HAL_ADC_Stop in board.c), so CONT and DMNGT may change. */
    LL_ADC_REG_SetContinuousMode(ADC1, LL_ADC_REG_CONV_CONTINUOUS);
    LL_ADC_REG_SetDataTransferMode(ADC1, LL_ADC_REG_DMA_TRANSFER_LIMITED);
    uint32_t got = 0u;
    if (HAL_DMA_Start(&dma, (uint32_t)(uintptr_t)&ADC1->DR, (uint32_t)(uintptr_t)buf, samples * 4u) == HAL_OK) {
        if (HAL_ADC_Start(&hadc1) == HAL_OK &&
            HAL_DMA_PollForTransfer(&dma, HAL_DMA_FULL_TRANSFER, 2u * samples / (ADC_RATE_HZ / 1000u) + 100u) == HAL_OK)
            got = samples;
        (void)HAL_ADC_Stop(&hadc1);
        (void)HAL_DMA_Abort(&dma);
    }
    (void)HAL_DMA_DeInit(&dma);
    /* Back to CubeMX's set-up: one conversion per start, result in DR. */
    LL_ADC_REG_SetContinuousMode(ADC1, LL_ADC_REG_CONV_SINGLE);
    LL_ADC_REG_SetDataTransferMode(ADC1, LL_ADC_REG_DR_TRANSFER);
    __HAL_ADC_CLEAR_FLAG(&hadc1, ADC_FLAG_OVR | ADC_FLAG_EOC | ADC_FLAG_EOS);
    return got;
}

/* ------------------------------------------------------------------ frame codec */

static size_t frame_encode(const uint8_t *payload, size_t len, uint8_t *frame, size_t cap)
{
    if (len + 4u > LINK_MAX_PAYLOAD || cap < LINK_HEADER_SIZE + len + 4u) return 0u;
    link_header(frame, LINK_FRAME_DATA, (uint16_t)(len + 4u));
    memcpy(frame + LINK_HEADER_SIZE, payload, len);
    const uint32_t crc = link_crc32(payload, len);
    for (unsigned i = 0; i < 4u; ++i) frame[LINK_HEADER_SIZE + len + i] = (uint8_t)(crc >> (8u * i));
    return LINK_HEADER_SIZE + len + 4u;
}

typedef struct {
    uint8_t *out;
    size_t cap, len;
} frame_sink_t;

static void frame_got(link_frame_kind_t kind, const uint8_t *payload, size_t len, void *user)
{
    frame_sink_t *sink = user;
    if (kind != LINK_FRAME_DATA || len < 4u || len - 4u > sink->cap) return;
    memcpy(sink->out, payload, len - 4u); /* without the CRC */
    sink->len = len - 4u;
}

static size_t frame_decode(const uint8_t *frame, size_t len, uint8_t *payload, size_t cap)
{
    static link_deframer_t s_deframer;
    frame_sink_t sink = {payload, cap, 0u};
    link_deframer_init(&s_deframer);
    link_deframer_push(&s_deframer, frame, len, frame_got, &sink);
    return sink.len;
}

/* ------------------------------------------------------------------ interrupt line */

#if SPARKCORE_BENCH_IRQ
/* FMAC is not used on this board. */
void FMAC_IRQHandler(void)
{
    spk_bench_irq_handler();
}
#endif

const spk_bench_port_t g_tc_bench_port = {
    .sha256_hw = sha256_hw,
    .crc32_hw = crc32_hw,
    .frame_encode = frame_encode,
    .frame_decode = frame_decode,
    .frame_name = "link framing (CRC-32)",
    .adc_capture = adc_capture,
    .adc_max_rate_hz = ADC_RATE_HZ,
    .dma_copy = dma_copy,
    .dma_dst = s_dma_dst,
    .dma_src = s_dma_src,
    .dma_len = DMA_LEN,
    .irq_number = (int)FMAC_IRQn,
    .irq_priority_bits = __NVIC_PRIO_BITS,
};
