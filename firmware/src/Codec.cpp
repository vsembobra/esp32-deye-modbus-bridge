#include "Codec.h"
#include <algorithm>
#include <cmath>

namespace codec {

// Round away binary-float artifacts from scaling: 99.00000000000001 with
// scale 0.1 must be exactly 99.0. Decimals are derived from the scale.
static double roundScaled(double v, double scale) {
  if (scale <= 0) scale = 1;
  double factor = 1;
  for (double s = scale; s < 0.999999 && factor < 1000000; s *= 10) factor *= 10;
  return round(v * factor) / factor;
}

// ---------------------------------------------------------------------------
// raw register helpers
// ---------------------------------------------------------------------------

// Read N registers as little-endian 16-bit words into an unsigned value.
static bool readUnsigned(const std::vector<uint16_t>& regs, const RegReader& rd, uint64_t& out) {
  out = 0;
  uint8_t shift = 0;
  for (uint16_t addr : regs) {
    uint16_t w;
    if (!rd(addr, w)) return false;
    out |= (uint64_t)w << shift;
    shift += 16;
  }
  return true;
}

// Same, interpreting the result as two's-complement (or sign-magnitude).
static bool readSigned(const std::vector<uint16_t>& regs, const RegReader& rd,
                       bool magnitude, int64_t& out) {
  uint64_t u;
  if (!readUnsigned(regs, rd, u)) return false;
  uint64_t maxint = (regs.size() >= 4) ? UINT64_MAX : ((1ULL << (16 * regs.size())) - 1);
  if (u > (maxint >> 1))
    out = magnitude ? -(int64_t)(u & (maxint >> 1)) : (int64_t)(u - maxint - 1);
  else
    out = (int64_t)u;
  return true;
}

// mask / bit / bitmask post-processing (read path)
static void applyMasks(const Item& it, uint64_t& v) {
  if (it.mask) v &= it.mask;
  if (it.bit >= 0) v = (v >> it.bit) & 1;
  if (it.bitmask) v = (v & it.bitmask) / it.bitmask;
}

String lookupLabel(const Item& it, long raw) {
  String def = it.lookup.empty() ? String(raw) : it.lookup[0].value;
  for (const auto& le : it.lookup) {
    if (le.hasKey && le.key == raw) return le.value;
    if (le.bit >= 0 && le.bitOr && (raw & (1L << le.bit)) == (1L << le.bit)) return le.value;
  }
  return def;
}

// ---------------------------------------------------------------------------
// decode
// ---------------------------------------------------------------------------

static bool decodeComposite(Item& it, const RegReader& rd) {
  double acc = 0;
  bool first = true;
  for (const auto& part : it.parts) {
    double scale = part.scale != 0 ? part.scale : it.scale;
    double v;
    if (part.isSigned) {
      int64_t s;
      if (!readSigned(part.regs, rd, it.magnitude, s)) return false;
      v = s * scale;
    } else {
      uint64_t u;
      if (!readUnsigned(part.regs, rd, u)) return false;
      v = u * scale;
    }
    switch (part.op) {
      case '-': acc -= v; break;
      case '*': acc *= v; break;
      case '/': if (v != 0) acc /= v; break;
      default:  acc += v; break;
    }
    first = false;
  }
  if (first) return false;
  it.value = roundScaled(acc, it.scale);
  it.text = "";
  return true;
}

static bool decodeAscii(Item& it, const RegReader& rd) {
  String s;
  for (uint16_t addr : it.regs) {
    uint16_t w;
    if (!rd(addr, w)) return false;
    char hi = (char)(w >> 8), lo = (char)(w & 0xFF);
    if (it.reverseBytes) {
      if (lo) s += lo;
      if (hi) s += hi;
    } else {
      if (hi) s += hi;
      if (lo) s += lo;
    }
  }
  it.text = s;
  return true;
}

static bool decodeVersion(Item& it, const RegReader& rd) {
  String s;
  bool hex = it.hexFmt;
  for (size_t i = 0; i < it.regs.size(); i++) {
    uint16_t w;
    if (!rd(it.regs[i], w)) return false;
    for (int shift = 12; shift >= 0; shift -= 4) {
      int nib = (w >> shift) & 0x0F;
      s += hex ? String(nib, HEX) : String(nib);
      if (shift) s += it.delim;
    }
    if (i + 1 < it.regs.size()) s += "-";
  }
  if (it.remove.length()) {
    int p;
    while ((p = s.indexOf(it.remove)) >= 0) s.remove(p, it.remove.length());
  }
  s.toUpperCase();
  it.text = s;
  return true;
}

static bool decodeDatetime(Item& it, const RegReader& rd) {
  uint16_t r0, r1, r2;
  if (it.regs.size() == 3) {
    if (!rd(it.regs[0], r0) || !rd(it.regs[1], r1) || !rd(it.regs[2], r2)) return false;
    char buf[24];
    snprintf(buf, sizeof(buf), "20%02u-%02u-%02u %02u:%02u:%02u",
             r0 >> 8, r0 & 0xFF, r1 >> 8, r1 & 0xFF, r2 >> 8, r2 & 0xFF);
    it.text = buf;
    return true;
  }
  if (it.regs.size() == 6) {
    uint16_t w[6];
    for (int i = 0; i < 6; i++)
      if (!rd(it.regs[i], w[i])) return false;
    char buf[24];
    snprintf(buf, sizeof(buf), "20%02u-%02u-%02u %02u:%02u:%02u",
             w[0], w[1], w[2], w[3], w[4], w[5]);
    it.text = buf;
    return true;
  }
  return false;
}

static bool decodeTime(Item& it, const RegReader& rd) {
  if (it.regs.size() == 1) {
    uint16_t w;
    if (!rd(it.regs[0], w)) return false;
    unsigned d = it.hexFmt ? 0x100 : (unsigned)it.dec;
    unsigned h = it.hexFmt ? (w >> 8) : w / d;
    unsigned m = it.hexFmt ? (w & 0xFF) : w % d;
    char buf[8];
    snprintf(buf, sizeof(buf), "%02u:%02u", h, m);
    it.text = buf;
    return true;
  }
  if (it.regs.size() >= 2) {
    uint16_t h, m;
    if (!rd(it.regs[0], h) || !rd(it.regs[1], m)) return false;
    char buf[8];
    snprintf(buf, sizeof(buf), "%02u:%02u", h, m);
    it.text = buf;
    return true;
  }
  return false;
}

bool decode(Item& it, const RegReader& rd) {
  it.valid = false;
  if (!it.parts.empty()) {
    if (!decodeComposite(it, rd)) return false;
    it.valid = true;
    return true;
  }
  if (it.regs.empty()) return false;

  switch (it.rule) {
    case 5: if (!decodeAscii(it, rd)) return false; break;
    case 7: if (!decodeVersion(it, rd)) return false; break;
    case 8: if (!decodeDatetime(it, rd)) return false; break;
    case 9: if (!decodeTime(it, rd)) return false; break;
    case 6: {  // raw bits, display as hex list
      String s;
      for (uint16_t addr : it.regs) {
        uint16_t w;
        if (!rd(addr, w)) return false;
        if (s.length()) s += " ";
        s += String(w, HEX);
      }
      it.text = s;
      break;
    }
    case 2:
    case 4: {  // signed
      int64_t raw;
      if (!readSigned(it.regs, rd, it.magnitude, raw)) return false;
      double v = raw;
      if (it.inverted) v = -v;
      v = (v - it.offset) * it.scale;
      if (it.divide) v = (int64_t)v / (int64_t)it.divide;
      it.value = roundScaled(v, it.scale);
      it.text = "";
      break;
    }
    case 1:
    case 3:
    default: {  // unsigned
      uint64_t raw;
      if (!readUnsigned(it.regs, rd, raw)) return false;
      applyMasks(it, raw);
      if (it.platform == Platform::Switch && it.swBit >= 0)
        raw = (raw >> it.swBit) & 1;
      if (it.range.set && ((double)raw < it.range.min || (double)raw > it.range.max)) {
        // out-of-range readings are treated as invalid, like solarman
        return false;
      }
      if (!it.lookup.empty()) {
        it.text = lookupLabel(it, (long)raw);
        it.value = (double)raw;
        break;
      }
      double v = ((double)raw - it.offset) * it.scale;
      if (it.divide) v = (int64_t)v / (int64_t)it.divide;
      it.value = roundScaled(v, it.scale);
      it.text = "";
      break;
    }
  }
  it.valid = true;
  return true;
}

// ---------------------------------------------------------------------------
// encode (write path, everything is validated here — UI is not trusted)
// ---------------------------------------------------------------------------

static bool parseHHMM(const String& s, int& h, int& m) {
  if (sscanf(s.c_str(), "%d:%d", &h, &m) != 2) return false;
  return h >= 0 && h <= 23 && m >= 0 && m <= 59;
}

bool encode(const Item& it, JsonVariant in, std::vector<uint16_t>& out, String& err) {
  out.clear();
  if (!it.writable) {
    err = "item is read-only";
    return false;
  }
  if (it.regs.empty()) {
    err = "item has no writable registers";
    return false;
  }

  switch (it.platform) {
    case Platform::Switch: {
      if (it.regs.size() != 1 || it.swBit > 15) {
        err = "unsupported switch register layout";
        return false;
      }
      bool on = in.is<bool>() ? in.as<bool>()
                              : (String(in.as<const char*>() ? in.as<const char*>() : "") == "on");
      long raw = on ? it.swOn : it.swOff;
      out.push_back((uint16_t)raw);
      return true;
    }

    case Platform::Select: {
      if (it.regs.size() != 1) {
        err = "multi-register selects are not supported";
        return false;
      }
      String want = in.as<String>();
      for (const auto& le : it.lookup) {
        if (le.hasKey && le.value == want) {
          out.push_back((uint16_t)le.key);
          return true;
        }
      }
      err = "unknown option: " + want;
      return false;
    }

    case Platform::Number: {
      if (!in.is<float>() && !in.is<int>() && !in.is<double>()) {
        err = "numeric value expected";
        return false;
      }
      double scaled = in.as<double>();
      // Configurable limits are already in displayed units (unlike range).
      if (it.config.set && (scaled < it.config.min || scaled > it.config.max)) {
        err = "value out of range " + String(it.config.min, 2) + ".." +
              String(it.config.max, 2);
        return false;
      }
      if (it.inverted) scaled = -scaled;
      double raw = scaled / (it.scale != 0 ? it.scale : 1) + it.offset;
      if (!isfinite(raw)) {
        err = "numeric value expected";
        return false;
      }
      // Never round silently: on a 10 W register 5005 W would become 5010 W
      // and the read-back check would still pass.
      const double nearest = std::round(raw);
      if (std::fabs(raw - nearest) > 1e-6 * std::max(1.0, std::fabs(raw))) {
        const double step = std::fabs(it.scale != 0 ? it.scale : 1);
        err = "value must be a multiple of " +
              String(step, step >= 1 ? 0 : step >= 0.1 ? 1 : step >= 0.01 ? 2 : 3);
        if (it.uom.length()) err += " " + it.uom;
        return false;
      }
      int64_t signedRaw = (int64_t)nearest;
      // YAML range limits apply to the raw register, before scale/offset.
      if (it.range.set &&
          (signedRaw < (int64_t)it.range.min || signedRaw > (int64_t)it.range.max)) {
        double lo = (it.range.min - it.offset) * it.scale;
        double hi = (it.range.max - it.offset) * it.scale;
        err = "value out of range " + String(lo, 2) + ".." + String(hi, 2);
        return false;
      }
      if (signedRaw < 0 && it.rule != 2 && it.rule != 4) {
        err = "negative values are not supported for this item";
        return false;
      }
      size_t bits = 16 * it.regs.size();
      if (bits > 64) {
        err = "value does not fit registers";
        return false;
      }
      uint64_t u;
      if (signedRaw < 0) {
        if (bits < 64 && signedRaw < -(1LL << (bits - 1))) {
          err = "value does not fit registers";
          return false;
        }
        u = (uint64_t)signedRaw;
        if (bits < 64) u &= (1ULL << bits) - 1;
      } else {
        u = (uint64_t)signedRaw;
        if (bits < 64 && u >= (1ULL << bits)) {
          err = "value does not fit registers";
          return false;
        }
      }
      for (size_t i = 0; i < it.regs.size(); i++) {
        out.push_back((uint16_t)(u & 0xFFFF));
        u >>= 16;
      }
      return true;
    }

    case Platform::Time: {
      int h, m;
      if (!parseHHMM(in.as<String>(), h, m)) {
        err = "time must be HH:MM";
        return false;
      }
      if (it.regs.size() == 1) {
        uint16_t raw = it.hexFmt ? (uint16_t)((h << 8) | m)
                                 : (uint16_t)(h * it.dec + m);
        if (it.range.set && raw > (uint16_t)it.range.max) {
          err = "time out of range";
          return false;
        }
        out.push_back(raw);
      } else {
        out.push_back((uint16_t)h);
        out.push_back((uint16_t)m);
      }
      return true;
    }

    case Platform::DateTime: {
      // input "YYYY-MM-DD HH:MM" (seconds optional)
      int Y, M, D, H, Min, S = 0;
      if (sscanf(in.as<String>().c_str(), "%d-%d-%d %d:%d:%d", &Y, &M, &D, &H, &Min, &S) < 5) {
        err = "datetime must be YYYY-MM-DD HH:MM[:SS]";
        return false;
      }
      if (Y < 2000 || M < 1 || M > 12 || D < 1 || D > 31 || H > 23 || Min > 59 || S > 59) {
        err = "datetime out of range";
        return false;
      }
      if (it.regs.size() == 3) {
        out.push_back((uint16_t)(((Y - 2000) << 8) | M));
        out.push_back((uint16_t)((D << 8) | H));
        out.push_back((uint16_t)((Min << 8) | S));
        return true;
      }
      if (it.regs.size() == 6) {
        out = {(uint16_t)(Y - 2000), (uint16_t)M, (uint16_t)D,
               (uint16_t)H, (uint16_t)Min, (uint16_t)S};
        return true;
      }
      err = "unsupported datetime register layout";
      return false;
    }

    default:
      err = "platform is not writable";
      return false;
  }
}

}  // namespace codec
