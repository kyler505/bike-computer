#pragma once

// Waveshare ESP32-S3-Touch-AMOLED-1.75 as sold: the shared 1.75 data with no
// GNSS receiver fitted. The variant with the receiver populated is
// waveshare_amoled_175_gnss.hpp; everything electrical that the two share
// lives in waveshare_amoled_175_common.hpp.
#include "waveshare_amoled_175_common.hpp"

namespace board {

namespace identity {
constexpr const char *target = "WAVESHARE_AMOLED_175";
constexpr bool amoled = true;
constexpr bool epaper = false;
}  // namespace identity

namespace display {
constexpr bool navigationMapMotion = true;
}  // namespace display

namespace gnss {
// No receiver is populated on this model. The RXD/TXD pads of the H2 header
// are the ESP32-S3 UART0 pins (GPIO43/44), not a receiver footprint; the
// vendor schematic's Q1 footprint for a Quectel LC76G reaches GPIO18 and
// GPIO17 through the link resistors R15 and R16 (unfitted on every model),
// its I2C slave the shared bus, and its RESET line expander pin EXIO7. The
// fitted variant's board file (the "-G" model) sets these.
#ifndef KYCYCLE_SIMULATED_GPS
constexpr bool fitted = false;
constexpr GnssModule module = GnssModule::none;
constexpr GnssTransport transport = GnssTransport::none;
// ESP32-S3 UART controller, and the pins as seen from the ESP32: rx is the
// receiver's TXD, tx is the receiver's RXD.
constexpr uint8_t uart = 2;
constexpr uint8_t rx = noPin;
constexpr uint8_t tx = noPin;
constexpr uint32_t baud = 0;
#else
// esp32sim delivers NMEA to UART1's FIFO. These pads are unused in the model.
constexpr bool fitted = true;
constexpr GnssModule module = GnssModule::simulatedNmea;
constexpr GnssTransport transport = GnssTransport::uart;
constexpr uint8_t uart = 1;
constexpr uint8_t rx = 18;
constexpr uint8_t tx = 17;
constexpr uint32_t baud = 115200;
#endif
constexpr uint8_t i2cCommandAddress = 0;
constexpr uint8_t i2cDataAddress = 0;
// Receiver RESET through a TCA9554 expander pin, or no reset control.
constexpr bool resetViaExpander = false;
constexpr uint8_t resetExpanderPin = 0;
}  // namespace gnss

}  // namespace board

// Whether the position-source part compiles its GNSS receiver implementation.
// Keep it equal to board::gnss::fitted.
#ifndef KYCYCLE_SIMULATED_GPS
#define BOARD_GNSS_FITTED 0
#else
#define BOARD_GNSS_FITTED 1
#endif
static_assert((BOARD_GNSS_FITTED != 0) == board::gnss::fitted,
              "GNSS macro and board data disagree");
static_assert(board::gnss::fitted ==
                  (board::gnss::transport != board::GnssTransport::none),
              "a fitted receiver needs a transport and an unfitted one none");
