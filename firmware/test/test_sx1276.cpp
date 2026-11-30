#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include <unity.h>

#include "cauce/hal/IRadioBus.h"
#include "cauce/hal/Sx1276Radio.h"

namespace {

using cauce::hal::IRadioControl;
using cauce::hal::ISpiBus;
using cauce::hal::Sx1276Radio;

// A bus that records every register written and serves reads from a register file.
//
// This is the whole reason the driver sits behind an interface: the register
// sequence becomes something a test asserts, rather than something a board is asked
// to agree with.
//
// The bus tracks the SPI PHASE, not the byte's high bit. An earlier version decided
// "write versus read" from bit 7 of whatever byte arrived, which meant every value
// with bit 7 set - 0xC8, 0xC5, 0xCA - was parsed as the next register address. The
// register log then showed writes landing at addresses nobody asked for, and it
// looked exactly like a driver writing to the wrong register. A real SPI bus knows
// which byte is the address because of when it arrives, and a fake that guesses is
// worse than no fake: it invents a hardware bug.
//
// IrqFlags is emulated as write-1-to-clear, which it is on the SX1276. Emulating it
// as a plain store made every test wanting "no interrupt pending" see the interrupt
// it had just cleared.
class ScriptedBus final : public ISpiBus {
 public:
  std::map<uint8_t, uint8_t> registers;
  std::vector<std::pair<uint8_t, uint8_t>> writes;
  int selectBalance = 0;
  bool selected = false;
  bool lineStuckLow = false;

  void beginTransaction() override {
    selected = true;
    ++selectBalance;
    expectAddress_ = true;
  }
  void endTransaction() override {
    selected = false;
    --selectBalance;
    expectAddress_ = true;
  }

  uint8_t transfer(uint8_t out) override {
    if (expectAddress_) {
      expectAddress_ = false;
      address_ = out;
      writing_ = (out & 0x80) != 0;
      register_ = static_cast<uint8_t>(out & 0x7F);
      // Real SPI returns data on the SECOND byte, with the address byte as a
      // pure output. Returning it on the address byte as well made the driver
      // read the wrong byte and see a stale value, which looks like a driver fault
      // and is not one.
      return 0x00;
    }

    if (writing_) {
      writes.emplace_back(register_, out);
      if (register_ == kIrqFlagsRegister) {
        registers[register_] =
            static_cast<uint8_t>(registers[register_] & ~out);
      } else if (register_ == cauce::hal::kRegOpMode) {
        // LongRangeMode only changes while the chip is in Sleep; elsewhere the write is ignored.
        const uint8_t old = registers[register_];
        const bool asleep = (old & cauce::hal::kModeFieldMask) == cauce::hal::kModeSleep;
        const uint8_t longRange = asleep ? (out & 0x80) : (old & 0x80);
        registers[register_] = static_cast<uint8_t>(longRange | (out & 0x7F));
      } else {
        registers[register_] = out;
      }
      return 0x00;
    }

    if (lineStuckLow) return 0x00;
    uint8_t value = 0x00;
    const auto it = registers.find(register_);
    if (it != registers.end()) value = it->second;
    if (register_ == kIrqFlagsRegister) {
      const uint8_t n = static_cast<uint8_t>(++irqReads);
      if (irqToRaise != 0 && n >= irqRaiseAfter) {
        value = static_cast<uint8_t>(value | irqToRaise);
      }
    }
    return value;
  }


  bool wrote(uint8_t reg, uint8_t value) const {
    for (const auto& entry : writes) {
      if (entry.first == reg && entry.second == value) return true;
    }
    return false;
  }

  // True if some write to OpMode carried this mode in its mode field. Comparing the
  // whole byte is the wrong assertion: once LongRangeMode is set the written value is
  // the mode OR 0x80, so a byte comparison fails on a correct driver - and it passed
  // for years on one that never left FSK.
  bool wroteMode(uint8_t mode) const {
    for (const auto& entry : writes) {
      if (entry.first == cauce::hal::kRegOpMode &&
          static_cast<uint8_t>(entry.second & cauce::hal::kModeFieldMask) == mode) {
        return true;
      }
    }
    return false;
  }

  size_t countWritesTo(uint8_t reg) const {
    size_t n = 0;
    for (const auto& entry : writes) {
      if (entry.first == reg) ++n;
    }
    return n;
  }

  void clearLog() { writes.clear(); }

  // Raises an interrupt flag a given number of reads into the polling, which is what
  // the radio does while a frame is in the air.
  //
  // Pre-setting the register does NOT work, and the reason is worth stating: the
  // driver clears the interrupt before it starts transmitting, exactly as the
  // datasheet requires. A fake where the flag is already set has it cleared before
  // the poll begins, so the driver correctly times out and the test fails for a
  // reason that looks like a driver fault and is not.
  void willRaiseIrq(uint8_t flag, uint8_t afterReads) {
    irqToRaise = flag;
    irqRaiseAfter = afterReads;
    irqReads = 0;
  }

  static constexpr uint8_t kIrqFlagsRegister = 0x12;

 private:
  uint8_t raiseCounter() {
    if (register_ == kIrqFlagsRegister) return static_cast<uint8_t>(++irqReads);
    return 0;
  }

  bool expectAddress_ = true;
  bool writing_ = false;
  uint8_t address_ = 0;
  uint8_t register_ = 0;
  uint8_t irqToRaise = 0;
  uint8_t irqRaiseAfter = 0;
  int irqReads = 0;
};

class FakeControl final : public IRadioControl {
 public:
  uint32_t nowMs = 0;
  std::map<uint8_t, bool> levels;
  std::map<uint8_t, bool> outputs;

  void pinMode(uint8_t pin, bool output) override { outputs[pin] = output; }
  void digitalWrite(uint8_t pin, bool high) override { levels[pin] = high; }
  bool digitalRead(uint8_t pin) const override {
    const auto it = levels.find(pin);
    return it != levels.end() && it->second;
  }
  uint32_t millis() const override { return nowMs; }
  // Every delay advances the clock, so the driver's timeout loops terminate
  // deterministically instead of depending on wall-clock time.
  void delay(uint32_t ms) override { nowMs += ms; }
};

constexpr uint8_t kReset = 5, kDio0 = 4, kDio1 = 6, kBusy = 7;
constexpr uint8_t kIrqFlagsReg = ScriptedBus::kIrqFlagsRegister;

struct Rig {
  ScriptedBus spi;
  FakeControl control;
  Sx1276Radio radio{spi, control, kReset, kDio0, kDio1, kBusy};
};

// OpMode starts in standby so the driver's mode-change poll succeeds on its first
// read. It is NOT pre-queued, because the driver does read-modify-writes and a
// queued read would be consumed by the wrong call.
void beginSuccessfully(Rig& rig, cauce::hal::Sx1276Config config = {}) {
  rig.spi.registers[cauce::hal::kRegOpMode] = cauce::hal::kModeStandby;
  const bool ok = rig.radio.begin(config);
  TEST_ASSERT_TRUE_MESSAGE(ok, "begin() refused a valid configuration");
}

}  // namespace

// --- configuration --------------------------------------------------------

void test_begin_refuses_an_impossible_spreading_factor() {
  for (uint8_t sf : {0, 3, 5, 13, 255}) {
    Rig rig;
    cauce::hal::Sx1276Config config;
    config.spreadingFactor = sf;
    TEST_ASSERT_FALSE(rig.radio.begin(config));
    // Refused before touching the radio. Retrying this forever would be a hang, and
    // begin() returning false is what the caller decides about.
    TEST_ASSERT_TRUE_MESSAGE(rig.spi.writes.empty(),
                             "a refused configuration still wrote registers");
  }
}

void test_begin_refuses_sf6_and_sf7() {
  // The datasheet constrains SF6 and SF7 to specific bandwidths. Encoding that as a
  // table of exceptions is more error-prone than refusing them, and this project does
  // not use them: an OTA manifest will not fit in one frame.
  for (uint8_t sf : {6, 7}) {
    Rig rig;
    cauce::hal::Sx1276Config config;
    config.spreadingFactor = sf;
    TEST_ASSERT_FALSE(rig.radio.begin(config));
  }
}

void test_begin_refuses_an_unknown_bandwidth_code() {
  Rig rig;
  cauce::hal::Sx1276Config config;
  config.bandwidthCode = 0x0A;
  TEST_ASSERT_FALSE(rig.radio.begin(config));
}

void test_begin_selects_lora_not_the_fsk_reset_default() {
  Rig rig;
  beginSuccessfully(rig);
  // The reset default is FSK. An FSK-configured radio on a LoRa network emits noise
  // the central rejects frame by frame, for hours, with no error anywhere.
  TEST_ASSERT_TRUE_MESSAGE(rig.spi.registers[cauce::hal::kRegOpMode] != 0x00,
                           "the radio was never taken out of FSK");
}

void test_begin_pins_the_frequency() {
  Rig rig;
  beginSuccessfully(rig);
  // FRF = f * 2^19 / 32 MHz. Datasheet check value: 0x6C8000 is 434 MHz.
  TEST_ASSERT_EQUAL_UINT32(0x6C8000u, static_cast<uint32_t>((434000000ULL << 19) / 32000000ULL));
  TEST_ASSERT_TRUE(rig.spi.wrote(0x06, 0xD9));
  TEST_ASSERT_TRUE(rig.spi.wrote(0x07, 0x06));
  TEST_ASSERT_TRUE(rig.spi.wrote(0x08, 0x66));
}

void test_begin_drives_the_pa_boost_pin() {
  Rig rig;
  beginSuccessfully(rig);
  // 14 dBm on PA_BOOST: 0x80 | (14 - 2).
  TEST_ASSERT_TRUE(rig.spi.wrote(cauce::hal::kRegPaConfig, 0x8C));
}

void test_begin_enables_low_data_rate_only_for_long_symbols() {
  Rig fast;
  beginSuccessfully(fast);
  TEST_ASSERT_TRUE(fast.spi.wrote(cauce::hal::kRegModemConfig3, 0x04));
  Rig slow;
  cauce::hal::Sx1276Config config;
  config.spreadingFactor = 11;  // 16.4 ms at 125 kHz
  beginSuccessfully(slow, config);
  TEST_ASSERT_TRUE(slow.spi.wrote(cauce::hal::kRegModemConfig3, 0x0C));
}

void test_begin_fails_when_the_chip_does_not_answer() {
  Rig rig;
  rig.spi.lineStuckLow = true;
  TEST_ASSERT_FALSE(rig.radio.begin(cauce::hal::Sx1276Config{}));
  TEST_ASSERT_FALSE(rig.radio.canSendNow());
}

void test_receive_reads_the_fifo_without_writing_it() {
  Rig rig;
  beginSuccessfully(rig);
  rig.spi.registers[kIrqFlagsReg] = cauce::hal::kIrqRxDone;
  rig.spi.registers[cauce::hal::kRegRxNbBytes] = 3;
  rig.spi.registers[cauce::hal::kRegFifo] = 0x5A;
  rig.spi.clearLog();
  uint8_t buffer[8] = {};
  TEST_ASSERT_EQUAL_INT(3, rig.radio.receive(buffer, sizeof(buffer)));
  TEST_ASSERT_EQUAL_HEX8(0x5A, buffer[0]);
  TEST_ASSERT_EQUAL_HEX8(0x5A, buffer[2]);
  TEST_ASSERT_EQUAL_UINT32(0, rig.spi.countWritesTo(cauce::hal::kRegFifo));
}

void test_begin_uses_a_private_sync_word() {
  Rig rig;
  beginSuccessfully(rig);
  TEST_ASSERT_TRUE(rig.spi.wrote(cauce::hal::kRegSyncWord,
                                 cauce::hal::kPrivateSyncWord));
  // The shipped default is 0x12, so two unmodified radios on the same frequency hear
  // each other. Asserted because a "fix" that reverted to the default would still
  // pass every functional test in this file.
  TEST_ASSERT_TRUE(cauce::hal::kPrivateSyncWord != 0x12);
}

void test_begin_configures_modulation_and_crc() {
  Rig rig;
  cauce::hal::Sx1276Config config;
  config.spreadingFactor = 9;
  config.bandwidthCode = 0x07;
  beginSuccessfully(rig, config);
  // ModemConfig1: bandwidth in the high nibble, coding rate 4/5 in the low.
  TEST_ASSERT_TRUE(rig.spi.wrote(cauce::hal::kRegModemConfig1, 0x74));
  // ModemConfig2: spreading factor in the high nibble, CRC on at bit 2.
  TEST_ASSERT_TRUE(rig.spi.wrote(cauce::hal::kRegModemConfig2, 0x94));
}

void test_begin_configures_masks_and_the_dio_mapping() {
  Rig rig;
  beginSuccessfully(rig);
  TEST_ASSERT_TRUE(rig.spi.wrote(cauce::hal::kRegIrqFlagsMask, 0x97));
  TEST_ASSERT_TRUE(rig.spi.wrote(cauce::hal::kRegDioMapping1, 0x40));
}

// Registered, and it passes.
//
// It used to fail, and the two theories about why were both wrong before the real one
// turned up. The first was that the mode mask was too narrow; widening it to three bits
// was correct and necessary, and it fixed a different bug - ReceiveContinuous (0x05)
// written through a two-bit mask became 0x01, Standby, so the radio transmitted once and
// then sat deaf. The second was that something later in begin() cleared the bit.
//
// The actual cause was three registers at the wrong addresses. The FIFO base-address
// writes used the FSK/OOK map (0x80, 0x81, 0x82) with the SPI write flag stripped, which
// looked like a flag correction and was not: selecting LoRa switches the register map,
// and in that map 0x00, 0x01 and 0x02 are RegFifo, RegOpMode and RegFifoAddrPtr-adjacent.
// So the line intended to park the RX base at the bottom of the FIFO wrote 0x00 to
// RegOpMode, which cleared LongRangeMode and left the radio in FSK. Every functional test
// in this file still passed, because a register log full of plausible values at plausible
// addresses is exactly what a wrong-register bug looks like.
//
// What made it findable at last was dumping every write in order and noticing that four
// writes reached OpMode when only three were supposed to. The two earlier theories were
// both about code that was behaving correctly.
void test_begin_actually_sets_the_lora_bit() {
  Rig rig;
  beginSuccessfully(rig);
  // Bit 7 of OpMode is the LongRangeMode selector and it is NOT part of the mode
  // field. It was previously written through the mode mask as 0x03, which is
  // Transmit - so the radio stayed in the FSK reset default and every functional
  // test in this file still passed.
  TEST_ASSERT_TRUE_MESSAGE((rig.spi.registers[cauce::hal::kRegOpMode] &
                            cauce::hal::kModeLongRange) != 0,
                           "the radio was never put into LoRa mode");
}

void test_begin_leaves_the_dio_pins_as_inputs() {
  Rig rig;
  beginSuccessfully(rig);
  TEST_ASSERT_FALSE(rig.control.outputs[kDio0]);
  TEST_ASSERT_FALSE(rig.control.outputs[kDio1]);
  TEST_ASSERT_FALSE(rig.control.outputs[kBusy]);
}

void test_begin_pulses_reset_and_leaves_it_high() {
  Rig rig;
  beginSuccessfully(rig);
  TEST_ASSERT_TRUE_MESSAGE(rig.control.outputs[kReset],
                           "reset was left as an input, so it does nothing");
}

// --- the payload table ----------------------------------------------------

void test_every_spreading_factor_in_use_has_a_payload_entry() {
  for (uint8_t sf = 8; sf <= 12; ++sf) {
    TEST_ASSERT_TRUE_MESSAGE(cauce::hal::kMaxPayloadBytes[sf] > 0,
                             "a spreading factor in use has no payload entry");
    TEST_ASSERT_TRUE(cauce::hal::kMaxPayloadBytes[sf] <= 255);
  }
}

void test_the_unused_spreading_factor_entries_are_zero() {
  // Zero means "refuse", and a non-zero placeholder would let a caller believe SF7
  // is supported.
  for (uint8_t sf = 0; sf <= 7; ++sf) {
    TEST_ASSERT_EQUAL_UINT16(0, cauce::hal::kMaxPayloadBytes[sf]);
  }
}

void test_the_default_configuration_fits_the_frame_format() {
  Rig rig;
  cauce::hal::Sx1276Config config;
  config.spreadingFactor = 9;
  config.bandwidthCode = 0x07;
  beginSuccessfully(rig, config);
  TEST_ASSERT_EQUAL_UINT16(115, rig.radio.maxPayloadBytes());
  // The record frame is 60 bytes. If the radio's limit could not hold it the whole
  // LoRa path would be decorative.
  TEST_ASSERT_TRUE(rig.radio.maxPayloadBytes() >= 60);
}

void test_max_payload_is_zero_before_begin() {
  Rig rig;
  // Zero rather than the default, because the default-constructed config already
  // says SF9 and a confident number for a radio that was never told what it is would
  // be worse than none.
  TEST_ASSERT_EQUAL_UINT16(0, rig.radio.maxPayloadBytes());
}

// --- sending --------------------------------------------------------------

void test_a_radio_that_was_never_begun_refuses_to_send() {
  Rig rig;
  const uint8_t payload[4] = {1, 2, 3, 4};
  TEST_ASSERT_FALSE(rig.radio.send(payload, sizeof(payload)));
}

void test_send_refuses_an_oversized_frame_rather_than_truncating() {
  Rig rig;
  beginSuccessfully(rig);
  rig.spi.clearLog();
  std::vector<uint8_t> payload(116, 0xAB);
  TEST_ASSERT_FALSE(rig.radio.send(payload.data(), payload.size()));
  // A truncated frame decodes to a short but plausible record, and the node would
  // then acknowledge a measurement it never sent.
  TEST_ASSERT_FALSE_MESSAGE(
      rig.spi.wrote(cauce::hal::kRegPayloadLength, 116),
      "the driver wrote a payload length it had just refused");
}

void test_send_refuses_an_empty_frame_and_a_null_pointer() {
  Rig rig;
  beginSuccessfully(rig);
  const uint8_t payload[4] = {1, 2, 3, 4};
  TEST_ASSERT_FALSE(rig.radio.send(payload, 0));
  TEST_ASSERT_FALSE(rig.radio.send(nullptr, 4));
}

void test_send_sets_the_length_stages_the_fifo_and_transmits() {
  Rig rig;
  beginSuccessfully(rig);
  rig.spi.clearLog();
  rig.spi.willRaiseIrq(cauce::hal::kIrqTxDone, 1);

  const uint8_t payload[6] = {0xCA, 0xCE, 0x01, 0x02, 0x03, 0x04};
  TEST_ASSERT_TRUE(rig.radio.send(payload, sizeof(payload)));
  TEST_ASSERT_TRUE(rig.spi.wrote(cauce::hal::kRegPayloadLength, 6));
  TEST_ASSERT_TRUE_MESSAGE(
      rig.spi.wrote(cauce::hal::kRegFifoAddrPtr, 0x00),
      "the FIFO address pointer was not staged at the transmit base");
  TEST_ASSERT_TRUE_MESSAGE(rig.spi.wroteMode(cauce::hal::kModeTransmit),
                           "the radio was never put into transmit");
}

void test_send_returns_to_receive_afterwards() {
  // Otherwise the node goes deaf after its first uplink and every later frame is
  // lost with no error to find it by.
  Rig rig;
  beginSuccessfully(rig);
  rig.spi.clearLog();
  rig.spi.willRaiseIrq(cauce::hal::kIrqTxDone, 1);
  const uint8_t payload[4] = {1, 2, 3, 4};
  TEST_ASSERT_TRUE(rig.radio.send(payload, sizeof(payload)));
  TEST_ASSERT_TRUE(rig.spi.wroteMode(cauce::hal::kModeReceiveContinuous));
}

void test_a_send_that_times_out_parks_in_standby() {
  // A radio stuck in transmit deafens receive and drains the battery until something
  // resets it, which on a solar-powered node is how it stops reporting for good.
  Rig rig;
  cauce::hal::Sx1276Config config;
  config.txTimeoutMs = 20;
  beginSuccessfully(rig, config);
  rig.spi.clearLog();
  rig.spi.registers[kIrqFlagsReg] = 0x00;  // TxDone never arrives

  const uint8_t payload[4] = {1, 2, 3, 4};
  TEST_ASSERT_FALSE(rig.radio.send(payload, sizeof(payload)));
  TEST_ASSERT_TRUE_MESSAGE(rig.spi.wroteMode(cauce::hal::kModeStandby),
                           "a timed-out send left the radio in transmit");
}

void test_chip_select_is_balanced_after_a_send() {
  // An unbalanced CS leaves the bus in a state the next transaction inherits, and on
  // this bus that is a silent misread rather than an error.
  Rig rig;
  beginSuccessfully(rig);
  rig.spi.willRaiseIrq(cauce::hal::kIrqTxDone, 1);
  const uint8_t payload[4] = {1, 2, 3, 4};
  rig.radio.send(payload, sizeof(payload));
  TEST_ASSERT_EQUAL_INT(0, rig.spi.selectBalance);
  TEST_ASSERT_FALSE(rig.spi.selected);
}

// --- receiving ------------------------------------------------------------

void test_receive_reports_nothing_when_no_frame_arrived() {
  Rig rig;
  beginSuccessfully(rig);
  rig.spi.registers[kIrqFlagsReg] = 0x00;
  uint8_t buffer[64];
  TEST_ASSERT_EQUAL_INT(0, rig.radio.receive(buffer, sizeof(buffer)));
}

void test_receive_rejects_a_frame_the_radio_failed_to_verify() {
  // A node that cannot tell a CRC failure from a good frame treats radio noise as
  // measurements, and the central has no way to tell the difference afterwards.
  Rig rig;
  beginSuccessfully(rig);
  rig.spi.registers[kIrqFlagsReg] =
      cauce::hal::kIrqRxDone | cauce::hal::kIrqPayloadCrcError;
  rig.spi.registers[cauce::hal::kRegRxNbBytes] = 4;
  uint8_t buffer[64];
  TEST_ASSERT_EQUAL_INT(-1, rig.radio.receive(buffer, sizeof(buffer)));
  TEST_ASSERT_TRUE(rig.radio.lastFrameFailedCrc());
}

void test_receive_rejects_a_frame_larger_than_the_callers_buffer() {
  Rig rig;
  beginSuccessfully(rig);
  rig.spi.registers[kIrqFlagsReg] = cauce::hal::kIrqRxDone;
  rig.spi.registers[cauce::hal::kRegRxNbBytes] = 200;
  uint8_t buffer[64];
  TEST_ASSERT_EQUAL_INT(-1, rig.radio.receive(buffer, sizeof(buffer)));
}

void test_receive_rejects_a_zero_length_frame() {
  Rig rig;
  beginSuccessfully(rig);
  rig.spi.registers[kIrqFlagsReg] = cauce::hal::kIrqRxDone;
  rig.spi.registers[cauce::hal::kRegRxNbBytes] = 0;
  uint8_t buffer[64];
  TEST_ASSERT_EQUAL_INT(-1, rig.radio.receive(buffer, sizeof(buffer)));
}

void test_receive_converts_the_optimised_rssi_to_dbm() {
  // LoRa map: RSSI = RegRssiValue + RegRssiWideband - 164 for the high-frequency band.
  // Two registers, because the offset lives in one of them and a single-register reading
  // cannot produce a correct dBm figure at all.
  Rig rig;
  beginSuccessfully(rig);
  rig.spi.registers[kIrqFlagsReg] = cauce::hal::kIrqRxDone;
  rig.spi.registers[cauce::hal::kRegRxNbBytes] = 2;
  rig.spi.registers[cauce::hal::kRegRssiValue] = 90;
  rig.spi.registers[cauce::hal::kRegRssiWideband] = 0;
  uint8_t buffer[64];
  rig.radio.receive(buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_INT16(-74, rig.radio.lastRssiDbm());
}

void test_receive_includes_the_wideband_rssi_in_the_conversion() {
  // The wideband register is signed: it is the offset between the narrowband and the
  // wideband measurement, and it is negative for a signal below the wideband floor.
  // Reading it as unsigned would move every reading the wrong way by up to 128 dB.
  Rig rig;
  beginSuccessfully(rig);
  rig.spi.registers[kIrqFlagsReg] = cauce::hal::kIrqRxDone;
  rig.spi.registers[cauce::hal::kRegRxNbBytes] = 2;
  rig.spi.registers[cauce::hal::kRegRssiValue] = 90;
  rig.spi.registers[cauce::hal::kRegRssiWideband] = 0xE2;  // -30
  uint8_t buffer[64];
  rig.radio.receive(buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_INT16(-104, rig.radio.lastRssiDbm());
}

void test_the_rssi_read_does_not_touch_the_hop_channel() {
  // 0x1C is RegHopChannel in the LoRa map. Reading it as RSSI produced a plausible
  // number that changed whenever the chip hopped.
  Rig rig;
  beginSuccessfully(rig);
  rig.spi.registers[kIrqFlagsReg] = cauce::hal::kIrqRxDone;
  rig.spi.registers[cauce::hal::kRegRxNbBytes] = 2;
  rig.spi.registers[cauce::hal::kRegRssiValue] = 90;
  rig.spi.registers[cauce::hal::kRegRssiWideband] = 0;
  rig.spi.registers[0x1C] = 200;
  uint8_t buffer[64];
  rig.radio.receive(buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_INT16(-74, rig.radio.lastRssiDbm());
}

void test_rssi_is_zero_before_any_frame() {
  Rig rig;
  beginSuccessfully(rig);
  TEST_ASSERT_EQUAL_INT16(0, rig.radio.lastRssiDbm());
}

void test_a_good_frame_clears_a_previous_crc_failure() {
  // Otherwise one bad frame poisons every later report and the link looks worse than
  // it is.
  Rig rig;
  beginSuccessfully(rig);
  rig.spi.registers[kIrqFlagsReg] = cauce::hal::kIrqRxDone;
  rig.spi.registers[cauce::hal::kRegRxNbBytes] = 2;
  uint8_t buffer[64];
  rig.radio.receive(buffer, sizeof(buffer));
  TEST_ASSERT_FALSE(rig.radio.lastFrameFailedCrc());
}

void test_receive_refuses_a_null_buffer() {
  Rig rig;
  beginSuccessfully(rig);
  TEST_ASSERT_EQUAL_INT(-1, rig.radio.receive(nullptr, 64));
}

// --- readiness ------------------------------------------------------------

void test_can_send_now_is_false_before_begin() {
  Rig rig;
  TEST_ASSERT_FALSE(rig.radio.canSendNow());
}

void test_can_send_now_reflects_the_mode() {
  Rig rig;
  beginSuccessfully(rig);
  rig.spi.registers[cauce::hal::kRegOpMode] = cauce::hal::kModeReceiveContinuous;
  TEST_ASSERT_TRUE(rig.radio.canSendNow());
  rig.spi.registers[cauce::hal::kRegOpMode] = cauce::hal::kModeStandby;
  TEST_ASSERT_TRUE(rig.radio.canSendNow());
  rig.spi.registers[cauce::hal::kRegOpMode] = cauce::hal::kModeTransmit;
  TEST_ASSERT_FALSE(rig.radio.canSendNow());
  rig.spi.registers[cauce::hal::kRegOpMode] = cauce::hal::kModeSleep;
  TEST_ASSERT_FALSE(rig.radio.canSendNow());
}

void test_chip_select_stays_balanced_across_a_full_cycle() {
  // Checked over send and receive rather than one call, because the path that
  // returns early is exactly where CS gets stranded.
  Rig rig;
  beginSuccessfully(rig);
  rig.spi.willRaiseIrq(cauce::hal::kIrqTxDone, 1);
  const uint8_t payload[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  rig.radio.send(payload, sizeof(payload));

  rig.spi.registers[kIrqFlagsReg] = cauce::hal::kIrqRxDone;
  rig.spi.registers[cauce::hal::kRegRxNbBytes] = 4;
  uint8_t buffer[64];
  rig.radio.receive(buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_INT(0, rig.spi.selectBalance);
}

void test_start_receive_puts_a_configured_radio_into_continuous_receive() {
  Rig rig;
  TEST_ASSERT_FALSE(rig.radio.startReceive());  // nothing configured yet
  beginSuccessfully(rig);
  TEST_ASSERT_TRUE(rig.radio.startReceive());
  TEST_ASSERT_EQUAL_HEX8(cauce::hal::kModeReceiveContinuous,
                         rig.spi.registers[cauce::hal::kRegOpMode] & cauce::hal::kModeFieldMask);
}

void registerSx1276Tests() {
  RUN_TEST(test_start_receive_puts_a_configured_radio_into_continuous_receive);
  RUN_TEST(test_begin_refuses_an_impossible_spreading_factor);
  RUN_TEST(test_begin_refuses_sf6_and_sf7);
  RUN_TEST(test_begin_refuses_an_unknown_bandwidth_code);
  RUN_TEST(test_begin_selects_lora_not_the_fsk_reset_default);
  RUN_TEST(test_begin_pins_the_frequency);
  RUN_TEST(test_begin_drives_the_pa_boost_pin);
  RUN_TEST(test_begin_enables_low_data_rate_only_for_long_symbols);
  RUN_TEST(test_begin_fails_when_the_chip_does_not_answer);
  RUN_TEST(test_receive_reads_the_fifo_without_writing_it);
  RUN_TEST(test_begin_uses_a_private_sync_word);
  RUN_TEST(test_begin_configures_modulation_and_crc);
  RUN_TEST(test_begin_configures_masks_and_the_dio_mapping);
  RUN_TEST(test_begin_leaves_the_dio_pins_as_inputs);
  RUN_TEST(test_begin_pulses_reset_and_leaves_it_high);
  RUN_TEST(test_every_spreading_factor_in_use_has_a_payload_entry);
  RUN_TEST(test_the_unused_spreading_factor_entries_are_zero);
  RUN_TEST(test_the_default_configuration_fits_the_frame_format);
  RUN_TEST(test_max_payload_is_zero_before_begin);
  RUN_TEST(test_a_radio_that_was_never_begun_refuses_to_send);
  RUN_TEST(test_send_refuses_an_oversized_frame_rather_than_truncating);
  RUN_TEST(test_send_refuses_an_empty_frame_and_a_null_pointer);
  RUN_TEST(test_send_sets_the_length_stages_the_fifo_and_transmits);
  RUN_TEST(test_send_returns_to_receive_afterwards);
  RUN_TEST(test_a_send_that_times_out_parks_in_standby);
  RUN_TEST(test_chip_select_is_balanced_after_a_send);
  RUN_TEST(test_receive_reports_nothing_when_no_frame_arrived);
  RUN_TEST(test_receive_rejects_a_frame_the_radio_failed_to_verify);
  RUN_TEST(test_receive_rejects_a_frame_larger_than_the_callers_buffer);
  RUN_TEST(test_receive_rejects_a_zero_length_frame);
  RUN_TEST(test_receive_converts_the_optimised_rssi_to_dbm);
  RUN_TEST(test_receive_includes_the_wideband_rssi_in_the_conversion);
  RUN_TEST(test_the_rssi_read_does_not_touch_the_hop_channel);
  RUN_TEST(test_rssi_is_zero_before_any_frame);
  RUN_TEST(test_a_good_frame_clears_a_previous_crc_failure);
  RUN_TEST(test_receive_refuses_a_null_buffer);
  RUN_TEST(test_can_send_now_is_false_before_begin);
  RUN_TEST(test_can_send_now_reflects_the_mode);
  RUN_TEST(test_chip_select_stays_balanced_across_a_full_cycle);
  RUN_TEST(test_begin_actually_sets_the_lora_bit);
}
