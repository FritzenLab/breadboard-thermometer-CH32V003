#include "debug.h"
#include <math.h>
#include <stdint.h>

/*
 * CH32V003J4M6 BREADBOARD THERMOMETER
 *
 * Physical pins (SOP8):
 *
 * Pin 2 = VSS (GND)
 * Pin 3 = PA2 = ADC channel 0
 * Pin 4 = VDD (3.3V or 5V)
 * Pin 5 = PC1 = I2C SDA
 * Pin 6 = PC2 = I2C SCL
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


/* ============================================================
   THERMISTOR
   ============================================================ */

#define NTC_R25_OHM              10000.0f   /* resistance at 25 C */
#define NTC_BETA_K               3940.0f
#define NTC_T25_KELVIN           298.15f
#define KELVIN_OFFSET            273.15f
#define FIXED_RESISTOR_OHM       10000.0f   /* PA2 to GND */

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

/* Each font pixel becomes FONT_SCALE_X x FONT_SCALE_Y screen pixels */
#define FONT_SCALE_X             2
#define FONT_SCALE_Y             2
#define FONT_SPACING             1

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

static const uint8_t font5x7[][5] =
{
    {0x3E, 0x51, 0x49, 0x45, 0x3E},   /*  0: '0' */
    {0x00, 0x42, 0x7F, 0x40, 0x00},   /*  1: '1' */
    {0x42, 0x61, 0x51, 0x49, 0x46},   /*  2: '2' */
    {0x21, 0x41, 0x45, 0x4B, 0x31},   /*  3: '3' */
    {0x18, 0x14, 0x12, 0x7F, 0x10},   /*  4: '4' */
    {0x27, 0x45, 0x45, 0x45, 0x39},   /*  5: '5' */
    {0x3C, 0x4A, 0x49, 0x49, 0x30},   /*  6: '6' */
    {0x01, 0x71, 0x09, 0x05, 0x03},   /*  7: '7' */
    {0x36, 0x49, 0x49, 0x49, 0x36},   /*  8: '8' */
    {0x06, 0x49, 0x49, 0x29, 0x1E},   /*  9: '9' */
    {0x00, 0x60, 0x60, 0x00, 0x00},   /* 10: '.' */
    {0x08, 0x08, 0x08, 0x00, 0x00},   /* 11: '-' */
    {0x07, 0x05, 0x07, 0x00, 0x00},   /* 12: degree */
    {0x3E, 0x41, 0x41, 0x41, 0x22}    /* 13: 'C' */
};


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

/* Finds the font entry and used columns of a character. Returns 0 if unknown. */
static uint8_t oled_glyph(char character, uint8_t *index,
                          uint8_t *first, uint8_t *last)
{
    *first = 0;
    *last  = 4;

    if (character >= '0' && character <= '9')
    {
        *index = character - '0';
    }
    else if (character == '.')
    {
        *index = 10;
        *first = 1;
        *last  = 2;
    }
    else if (character == '-')
    {
        *index = 11;
        *last  = 2;
    }
    else if (character == DEGREE_CHAR)
    {
        *index = 12;
        *last  = 2;
    }
    else if (character == 'C')
    {
        *index = 13;
    }
    else
    {
        return 0;
    }

    return 1;
}

/* Draws one scaled character and returns the cursor advance in pixels */
static uint8_t oled_draw_char(uint8_t x, uint8_t y, char character)
{
    uint8_t index, first, last;

    if (!oled_glyph(character, &index, &first, &last))
        return 0;

    for (uint8_t column = first; column <= last; column++)
    {
        uint8_t bits = font5x7[index][column];

        for (uint8_t row = 0; row < 7; row++)
        {
            if (!(bits & (1 << row)))
                continue;

            for (uint8_t dx = 0; dx < FONT_SCALE_X; dx++)
            {
                for (uint8_t dy = 0; dy < FONT_SCALE_Y; dy++)
                {
                    oled_set_pixel(x + (column - first) * FONT_SCALE_X + dx,
                                   y + row * FONT_SCALE_Y + dy);
                }
            }
        }
    }

    return (last - first + 1) * FONT_SCALE_X + FONT_SPACING;
}

static uint8_t oled_text_width(const char *text)
{
    uint8_t width = 0;
    uint8_t index, first, last;

    for (; *text != '\0'; text++)
    {
        if (oled_glyph(*text, &index, &first, &last))
            width += (last - first + 1) * FONT_SCALE_X + FONT_SPACING;
    }

    return width ? width - FONT_SPACING : 0;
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
    uint8_t y = (OLED_HEIGHT - 7 * FONT_SCALE_Y) / 2;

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
    SystemCoreClockUpdate();

    tick_init();
    i2c_init();
    adc_init();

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
    }
}