// Pin numbers of the ats-mini board (ESP32-S3-WROOM-1 N16R8 + SI4732-A10), from the ats-mini
// firmware's Board.h. The board needs the "1-pin mod": a wire from SI4732 LOUT (pin 1) to IO11.
#pragma once

// SI4732 radio chip
#define PIN_POWER_ON  15   // SI4732 supply enable (1 = on)
#define PIN_RESET     16   // SI4732 reset
#define PIN_I2C_SCL   17
#define PIN_I2C_SDA   18
#define PIN_AUDIO_MUTE 3   // hardware L/R mute (1 = mute)
#define PIN_AMP_EN    10   // speaker amplifier enable (1 = on)

// Display: ST7789, 170x320, 8-bit parallel bus (tft_setup.h has the pins)
#define PIN_LCD_BL    38   // backlight PWM

// Rotary encoder
#define PIN_ENC_A     2
#define PIN_ENC_B     1
#define PIN_ENC_BTN   21

// Battery voltage through a resistor divider (ADC1_CH3)
#define PIN_VBAT      4

// Audio capture: SI4732 LOUT -> IO11 (ADC2_CH0)
#define PIN_ADC       11
#define ADC2_CH       0    // ESP32-S3: GPIO11..20 are ADC2_CH0..9

// e-Czas signal
#define ECZAS_FREQ_KHZ 224  // USB (upper sideband) 1 kHz below the 225 kHz carrier gives a 1 kHz tone
#define ECZAS_VOLUME   63   // SI4732 volume for the ADC. The maximum uses only ~10% of the ADC range.
