#pragma once
// Shared pin policy for digital inputs and relay outputs on ESP32-S3.
inline bool usableGpioPin(int pin, int rs485Tx, int rs485Rx, int rs485De) {
  if (pin < 0 || pin > 48) return false;
  if (pin == rs485Tx || pin == rs485Rx || pin == rs485De) return false;
  // USB, octal flash/PSRAM, UART0 logs and input-only/strapping pins.
  if (pin == 0 || pin == 19 || pin == 20 || (pin >= 26 && pin <= 37) ||
      pin == 43 || pin == 44 || pin == 45 || pin == 46) return false;
  return true;
}
