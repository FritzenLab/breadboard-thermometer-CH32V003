#include "debug.h"
#include <math.h>
#include <stdint.h>
#include "figtree_font.h"

/*
 * CH32V003J4M6 BREADBOARD THERMOMETER
 *
 * Physical pins (SOIC8):
 *
 * Pin 2 = VSS (GND)
 * Pin 3 = PA2 = ADC channel 0
 * Pin 4 = VDD (3.3V or 5V)
 * Pin 5 = PC1 = I2C SDA
 * Pin 6 = PC2 = I2C SCL
 * Pin 8 = SWIO (PD1) and LED (PD4) - same pin, two functions
 * 
 * Voltage divider:
 *
 * VDD ---- NTC thermistor (10k) ---- PA2 ---- 10k Ohm ---- GND
 *
 * The top of the NTC MUST go to the same VDD that powers the chip:
 * VDD is also the ADC reference, so the reading is ratiometric and
 * does not depend on the exact supply voltage.
 *
 * OLED: SSD1306, 64 x 32 pixels, I2C address 0x3C
 *
 * One temperature reading every 5 s, moving average of 10 readings.
 *
 * Pinout: https://www.wch-ic.com/downloads/CH32V003DS0_PDF.html
 */

 #include <stdbool.h>

/* ============================================================
   THERMISTOR
   ============================================================ */

#define NTC_R25_OHM              10000.0f   /* resistance at 25 C */
#define NTC_BETA_K               3940.0f
#define NTC_T25_KELVIN           298.15f
#define KELVIN_OFFSET            273.15f
#define FIXED_RESISTOR_OHM       10000.0f   /* PA2 to GND */

#define LED_PORT GPIOD
#define LED_PIN  GPIO_Pin_4

/* Calibration trim in hundredths of a degree: -150 means -1.50 C */
#define TEMPERATURE_OFFSET_CENTI 0

#define ADC_FULL_SCALE           1023U      /* 10-bit ADC */

/* Readings this close to the rails mean open or shorted sensor */
#define ADC_FAULT_LOW            5U
#define ADC_FAULT_HIGH           1018U

#define MOVING_AVERAGE_SIZE      10
#define TEMPERATURE_INVALID      INT32_MIN


/* ============================================================
   OLED
   ============================================================ */

#define OLED_ADDRESS             0x3C

#define OLED_WIDTH               64
#define OLED_HEIGHT              32

#define OLED_PAGES               4
#define OLED_COLUMN_OFFSET       32

#define DEGREE_CHAR              '*'        /* drawn as the degree symbol */


/* ============================================================
   I2C
   ============================================================ */

#define I2C_SPEED                100000UL
#define I2C_TIMEOUT              10000U


/* ============================================================
   TIMING (10 ms SysTick)
   ============================================================ */

#define UPDATE_INTERVAL_MS       5000UL
#define TICK_PERIOD_MS           10UL
#define UPDATE_TICKS             (UPDATE_INTERVAL_MS / TICK_PERIOD_MS)
#define OLED_POWERUP_TICKS       (500UL / TICK_PERIOD_MS)

volatile uint32_t tick10ms = 0;

/* volatile: modified inside an interrupt handler */
static volatile uint32_t systemTicks = 0;

/*
 * WCH "fast interrupt" attribute (needs the WCH GCC toolchain).
 * PFIC chapter: https://www.wch-ic.com/downloads/CH32V003RM_PDF.html
 */
void SysTick_Handler(void) __attribute__((interrupt("WCH-Interrupt-fast")));

void SysTick_Handler(void)
{
    SysTick->SR = 0;    /* clear the compare-match flag */
    systemTicks++;
    tick10ms++; // LED tick
}

static void tick_init(void)
{
    SysTick->CTLR = 0;
    SysTick->SR   = 0;
    SysTick->CNT  = 0;

    /*
     * Counter runs from HCLK, so 10 ms = HCLK / 100 counts.
     * SysTick chapter: https://www.wch-ic.com/downloads/CH32V003RM_PDF.html
     */
    SysTick->CMP = (SystemCoreClock / (1000UL / TICK_PERIOD_MS)) - 1UL;

    /*
     * WCH spells it "SysTicK_IRQn" (capital K).
     * https://github.com/openwch/ch32v003/blob/main/EVT/EXAM/SRC/Peripheral/inc/ch32v00x.h
     */
    NVIC_EnableIRQ(SysTicK_IRQn);

    /*
     * 0x0F = enable counter, enable IRQ, clock = HCLK, auto-reload.
     * STK_CTLR register: https://www.wch-ic.com/downloads/CH32V003RM_PDF.html
     */
    SysTick->CTLR = 0x0F;
}


/* ============================================================
   OLED FRAMEBUFFER AND FONT (5x7, column data, bit 0 = top)
   ============================================================ */

static uint8_t oledBuffer[OLED_WIDTH * OLED_PAGES];

void LED_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStructure = {0};

    RCC_APB2PeriphClockCmd(
        RCC_APB2Periph_GPIOD | RCC_APB2Periph_AFIO,
        ENABLE
    );

    // PD1 and PD5 share physical pin 8.
    // Leave both as floating inputs.

    GPIO_InitStructure.GPIO_Pin =
        GPIO_Pin_1 | GPIO_Pin_5;

    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_IN_FLOATING;

    GPIO_Init(GPIOD, &GPIO_InitStructure);

    // Configure PD4 as push-pull output.

    GPIO_InitStructure.GPIO_Pin = GPIO_Pin_4;
    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_Out_PP;
    GPIO_InitStructure.GPIO_Speed = GPIO_Speed_2MHz;

    GPIO_Init(LED_PORT, &GPIO_InitStructure);
}

/* ============================================================
   I2C
   ============================================================ */

static void i2c_init(void)
{
    GPIO_InitTypeDef GPIO_InitStructure = {0};
    I2C_InitTypeDef  I2C_InitStructure  = {0};

    /* https://github.com/openwch/ch32v003/blob/main/EVT/EXAM/SRC/Peripheral/inc/ch32v00x_rcc.h */
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOC | RCC_APB2Periph_AFIO, ENABLE);
    RCC_APB1PeriphClockCmd(RCC_APB1Periph_I2C1, ENABLE);

    /*
     * PC1 = SDA, PC2 = SCL: alternate function, open drain.
     * https://github.com/openwch/ch32v003/blob/main/EVT/EXAM/SRC/Peripheral/inc/ch32v00x_gpio.h
     */
    GPIO_InitStructure.GPIO_Pin   = GPIO_Pin_1 | GPIO_Pin_2;
    GPIO_InitStructure.GPIO_Mode  = GPIO_Mode_AF_OD;
    GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(GPIOC, &GPIO_InitStructure);

    /* https://github.com/openwch/ch32v003/blob/main/EVT/EXAM/SRC/Peripheral/inc/ch32v00x_i2c.h */
    I2C_InitStructure.I2C_ClockSpeed          = I2C_SPEED;
    I2C_InitStructure.I2C_Mode                = I2C_Mode_I2C;
    I2C_InitStructure.I2C_DutyCycle           = I2C_DutyCycle_2;
    I2C_InitStructure.I2C_OwnAddress1         = 0x00;
    I2C_InitStructure.I2C_Ack                 = I2C_Ack_Enable;
    I2C_InitStructure.I2C_AcknowledgedAddress = I2C_AcknowledgedAddress_7bit;
    I2C_Init(I2C1, &I2C_InitStructure);

    I2C_Cmd(I2C1, ENABLE);
    I2C_AcknowledgeConfig(I2C1, ENABLE);
}

/*
 * Waits for an I2C master event. Returns 0 on timeout.
 * Events: https://github.com/openwch/ch32v003/blob/main/EVT/EXAM/SRC/Peripheral/inc/ch32v00x_i2c.h
 */
static uint8_t i2c_wait_event(uint32_t event)
{
    uint16_t timeout = I2C_TIMEOUT;

    while (!I2C_CheckEvent(I2C1, event))
    {
        if (--timeout == 0)
            return 0;
    }

    return 1;
}

static void i2c_write(uint8_t address, const uint8_t *data, uint16_t length)
{
    uint16_t timeout = I2C_TIMEOUT;

    while (I2C_GetFlagStatus(I2C1, I2C_FLAG_BUSY))
    {
        if (--timeout == 0)
            return;
    }

    I2C_GenerateSTART(I2C1, ENABLE);

    if (i2c_wait_event(I2C_EVENT_MASTER_MODE_SELECT))
    {
        /* The function expects the 7-bit address already shifted left */
        I2C_Send7bitAddress(I2C1, address << 1, I2C_Direction_Transmitter);

        if (i2c_wait_event(I2C_EVENT_MASTER_TRANSMITTER_MODE_SELECTED))
        {
            for (uint16_t i = 0; i < length; i++)
            {
                I2C_SendData(I2C1, data[i]);

                if (!i2c_wait_event(I2C_EVENT_MASTER_BYTE_TRANSMITTED))
                    break;
            }
        }
    }

    I2C_GenerateSTOP(I2C1, ENABLE);
}


/* ============================================================
   OLED (SSD1306)
   Commands: https://cdn-shop.adafruit.com/datasheets/SSD1306.pdf
   ============================================================ */

static void oled_command(uint8_t command)
{
    uint8_t data[2] = {0x00, command};   /* 0x00 = command control byte */

    i2c_write(OLED_ADDRESS, data, 2);
}

static void oled_init(void)
{
    /* SSD1306 command table: https://cdn-shop.adafruit.com/datasheets/SSD1306.pdf */
    static const uint8_t commands[] =
    {
        0xAE,           /* display off */
        0xD5, 0x80,     /* clock divide */
        0xA8, 0x1F,     /* multiplex ratio: 32 rows */
        0xD3, 0x00,     /* display offset */
        0x40,           /* start line 0 */
        0x8D, 0x14,     /* charge pump on */
        0x20, 0x02,     /* page addressing mode */
        0xA0,           /* segment remap reversed (PCB pins at the bottom) */
        0xC0,           /* COM scan direction reversed */
        // 0xA1,           /* segment remap (PCB pins at the top) */
        // 0xC8,           /* COM scan direction */
        0xDA, 0x12,     /* COM pins configuration */
        0x81, 0x8F,     /* contrast */
        0xD9, 0xF1,     /* pre-charge */
        0xDB, 0x40,     /* VCOMH level */
        0xA4,           /* display follows RAM */
        0xA6,           /* normal (not inverted) */
        0xAF            /* display on */
    };

    for (uint8_t i = 0; i < sizeof(commands); i++)
        oled_command(commands[i]);
}

static void oled_clear(void)
{
    for (uint16_t i = 0; i < sizeof(oledBuffer); i++)
        oledBuffer[i] = 0;
}

static void oled_set_pixel(uint8_t x, uint8_t y)
{
    if (x >= OLED_WIDTH || y >= OLED_HEIGHT)
        return;

    /*
     * Each byte is 8 vertical pixels, organized in pages.
     * GDDRAM section: https://cdn-shop.adafruit.com/datasheets/SSD1306.pdf
     */
    oledBuffer[(y / 8) * OLED_WIDTH + x] |= (1 << (y % 8));
}


/* Finds a glyph in the Figtree bitmap font */
static const FigtreeGlyph *oled_glyph(char character)
{
    for (uint8_t i = 0; i < FIGTREE_GLYPH_COUNT; i++)
    {
        if (figtreeGlyphs[i].character == character)
            return &figtreeGlyphs[i];
    }

    return 0;
}


/* Draws one proportional Figtree character.
   y is the text baseline, not the top position. */
static uint8_t oled_draw_char(uint8_t x, uint8_t y, char character)
{
    const FigtreeGlyph *glyph = oled_glyph(character);

    if (!glyph)
        return 0;

    for (uint8_t row = 0; row < glyph->height; row++)
    {
        int16_t pixelY = (int16_t)y + glyph->y_offset + row;

        if (pixelY < 0 || pixelY >= OLED_HEIGHT)
            continue;

        for (uint8_t column = 0; column < glyph->width; column++)
        {
            uint16_t mask = (uint16_t)1U <<
                            (glyph->width - 1U - column);

            if (glyph->rows[row] & mask)
                oled_set_pixel(x + column, (uint8_t)pixelY);
        }
    }

    return glyph->advance;
}


/* Calculates the complete proportional text width */
static uint8_t oled_text_width(const char *text)
{
    uint16_t width = 0;

    while (*text)
    {
        const FigtreeGlyph *glyph = oled_glyph(*text);

        if (glyph)
            width += glyph->advance;

        text++;
    }

    /*if (width > 0)
        width -= FIGTREE_SPACING;*/

    return (uint8_t)width;
}

/* temperature is in hundredths of a degree: 2537 = 25.37 C */
static void oled_draw_temperature(int32_t temperature)
{
    char text[10];
    uint8_t n = 0;

    if (temperature == TEMPERATURE_INVALID)
    {
        text[n++] = '-';
        text[n++] = '-';
        text[n++] = '.';
        text[n++] = '-';
    }
    else
    {
        /* Round to tenths of a degree */
        int32_t tenths = (temperature + (temperature >= 0 ? 5 : -5)) / 10;

        if (tenths < 0)
        {
            text[n++] = '-';
            tenths = -tenths;
        }

        int32_t whole = tenths / 10;

        if (whole >= 100)
            text[n++] = '0' + (whole / 100) % 10;
        if (whole >= 10)
            text[n++] = '0' + (whole / 10) % 10;
        text[n++] = '0' + whole % 10;

        /* No room for the decimal place at 100 C and above */
        if (whole < 100)
        {
            text[n++] = '.';
            text[n++] = '0' + tenths % 10;
        }
    }

    text[n++] = DEGREE_CHAR;
    text[n++] = 'C';
    text[n]   = '\0';

    uint8_t x = (OLED_WIDTH - oled_text_width(text)) / 2;
    uint8_t y = (OLED_HEIGHT - FIGTREE_LINE_HEIGHT) / 2
            + FIGTREE_ASCENT;

    for (uint8_t i = 0; i < n; i++)
        x += oled_draw_char(x, y, text[i]);
}

static void oled_update(void)
{
    uint8_t packet[OLED_WIDTH + 1];

    packet[0] = 0x40;   /* 0x40 = data control byte */

    for (uint8_t page = 0; page < OLED_PAGES; page++)
    {
        /* Page and column address: https://cdn-shop.adafruit.com/datasheets/SSD1306.pdf */
        oled_command(0xB0 | page);
        oled_command(0x00 | (OLED_COLUMN_OFFSET & 0x0F));
        oled_command(0x10 | (OLED_COLUMN_OFFSET >> 4));

        for (uint8_t column = 0; column < OLED_WIDTH; column++)
            packet[column + 1] = oledBuffer[page * OLED_WIDTH + column];

        i2c_write(OLED_ADDRESS, packet, sizeof(packet));
    }
}


/* ============================================================
   ADC
   ============================================================ */

static void adc_init(void)
{
    GPIO_InitTypeDef GPIO_InitStructure = {0};
    ADC_InitTypeDef  ADC_InitStructure  = {0};

    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA | RCC_APB2Periph_ADC1, ENABLE);

    /*
     * ADC clock = 48 MHz / 8 = 6 MHz.
     * https://github.com/openwch/ch32v003/blob/main/EVT/EXAM/SRC/Peripheral/inc/ch32v00x_rcc.h
     */
    RCC_ADCCLKConfig(RCC_PCLK2_Div8);

    /* PA2 as analog input */
    GPIO_InitStructure.GPIO_Pin  = GPIO_Pin_2;
    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_AIN;
    GPIO_Init(GPIOA, &GPIO_InitStructure);

    /* https://github.com/openwch/ch32v003/blob/main/EVT/EXAM/SRC/Peripheral/inc/ch32v00x_adc.h */
    ADC_DeInit(ADC1);
    ADC_InitStructure.ADC_Mode               = ADC_Mode_Independent;
    ADC_InitStructure.ADC_ScanConvMode       = DISABLE;
    ADC_InitStructure.ADC_ContinuousConvMode = DISABLE;
    ADC_InitStructure.ADC_ExternalTrigConv   = ADC_ExternalTrigConv_None;
    ADC_InitStructure.ADC_DataAlign          = ADC_DataAlign_Right;
    ADC_InitStructure.ADC_NbrOfChannel       = 1;
    ADC_Init(ADC1, &ADC_InitStructure);

    ADC_Cmd(ADC1, ENABLE);

    /* Calibration: ADC chapter, https://www.wch-ic.com/downloads/CH32V003RM_PDF.html */
    ADC_ResetCalibration(ADC1);
    while (ADC_GetResetCalibrationStatus(ADC1));

    ADC_StartCalibration(ADC1);
    while (ADC_GetCalibrationStatus(ADC1));
}

static uint16_t adc_read(void)
{
    /*
     * Channel 0 = PA2. Long sample time for a stable reading.
     * https://github.com/openwch/ch32v003/blob/main/EVT/EXAM/SRC/Peripheral/inc/ch32v00x_adc.h
     */
    ADC_RegularChannelConfig(ADC1, ADC_Channel_0, 1, ADC_SampleTime_241Cycles);
    ADC_SoftwareStartConvCmd(ADC1, ENABLE);

    while (!ADC_GetFlagStatus(ADC1, ADC_FLAG_EOC));

    return ADC_GetConversionValue(ADC1);
}

/* 8 quick samples to reduce noise inside one reading */
static uint16_t adc_read_average(void)
{
    uint32_t sum = 0;

    for (uint8_t i = 0; i < 8; i++)
        sum += adc_read();

    return (uint16_t)((sum + 4) / 8);
}


/* ============================================================
   MOVING AVERAGE
   https://en.wikipedia.org/wiki/Moving_average#Simple_moving_average
   ============================================================ */

static int32_t averageBuffer[MOVING_AVERAGE_SIZE];
static int32_t averageSum   = 0;
static uint8_t averageIndex = 0;
static uint8_t averageCount = 0;

static void moving_average_reset(void)
{
    averageSum   = 0;
    averageIndex = 0;
    averageCount = 0;
}

/*
 * Adds a sample and returns the average of the last 10.
 * While the window is filling, only the collected samples are used,
 * so the very first reading is already correct.
 */
static int32_t moving_average(int32_t sample)
{
    if (averageCount == MOVING_AVERAGE_SIZE)
        averageSum -= averageBuffer[averageIndex];   /* drop the oldest */
    else
        averageCount++;

    averageBuffer[averageIndex] = sample;
    averageSum += sample;
    averageIndex = (averageIndex + 1) % MOVING_AVERAGE_SIZE;

    /* Round to nearest, also for negative values */
    int32_t half = averageCount / 2;

    return (averageSum + (averageSum >= 0 ? half : -half)) / averageCount;
}


/* ============================================================
   TEMPERATURE
   ============================================================ */

/*
 * Reads the NTC and returns the filtered temperature in hundredths
 * of a degree Celsius, or TEMPERATURE_INVALID on a sensor fault.
 */
static int32_t getTemperature(void)
{
    uint16_t adc = adc_read_average();

    if (adc <= ADC_FAULT_LOW || adc >= ADC_FAULT_HIGH)
    {
        moving_average_reset();   /* do not mix old data after a fault */
        return TEMPERATURE_INVALID;
    }

    /* NTC on top of the divider: R_ntc = R_fixed * (1023 - adc) / adc */
    float resistance = FIXED_RESISTOR_OHM *
                       (float)(ADC_FULL_SCALE - adc) / (float)adc;

    /*
     * Beta equation: 1/T = 1/T25 + ln(R/R25) / Beta   (T in kelvin)
     * https://en.wikipedia.org/wiki/Thermistor#B_or_%CE%B2_parameter_equation
     * logf(): https://en.cppreference.com/w/c/numeric/math/log
     */
    float inverseKelvin = 1.0f / NTC_T25_KELVIN +
                          logf(resistance / NTC_R25_OHM) / NTC_BETA_K;

    float celsius = 1.0f / inverseKelvin - KELVIN_OFFSET;

    int32_t centi = (int32_t)(celsius * 100.0f +
                              (celsius >= 0.0f ? 0.5f : -0.5f));

    return moving_average(centi + TEMPERATURE_OFFSET_CENTI);
}


/* ============================================================
   MAIN
   ============================================================ */

int main(void)
{
    // Divide the 8 MHz system clock (configured on "platformio.ini") by 2
    RCC_HCLKConfig(RCC_SYSCLK_Div2);

    SystemCoreClockUpdate();

    tick_init();
    i2c_init();
    adc_init();
    LED_Init();    // IMPORTANT: Initialize PD1!
    
    uint8_t  oledReady  = 0;
    uint32_t nextUpdate = 0;

    while (1)
    {
        uint32_t now = systemTicks;

        /* Non-blocking 500 ms OLED power-up wait */
        if (!oledReady)
        {
            if (now >= OLED_POWERUP_TICKS)
            {
                oled_init();
                oledReady  = 1;
                nextUpdate = now;    /* first reading right away */
            }

            continue;
        }

        /* Signed subtraction stays correct when the counter wraps */
        if ((int32_t)(now - nextUpdate) >= 0)
        {
            nextUpdate += UPDATE_TICKS;

            int32_t temperature = getTemperature();

            oled_clear();
            oled_draw_temperature(temperature);
            oled_update();
        }

        static uint32_t lastBlink = 0;
        static bool ledStatus = false;

        if (tick10ms - lastBlink >= 20)
        {
            lastBlink = tick10ms;

            ledStatus = !ledStatus;

            GPIO_WriteBit(LED_PORT, LED_PIN,
                    ledStatus ? Bit_SET : Bit_RESET);
        }

    }
}