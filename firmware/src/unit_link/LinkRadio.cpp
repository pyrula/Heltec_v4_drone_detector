#include "LinkRadio.h"

#include <string.h>

namespace unitlink {

namespace {

const int8_t NO_SIGNAL = -128;

// Writes into a buffer and never beyond it: what does not fit makes the whole thing "does not fit".
class Writer {
public:
  Writer(uint8_t* dest, size_t size) : _dest(dest), _size(size), _len(0), _fits(true) { }

  void u8(uint8_t value) {
    if (_len < _size) {
      _dest[_len++] = value;
    } else {
      _fits = false;
    }
  }
  void i8(int8_t value) { u8((uint8_t)value); }
  void u16(uint16_t value) {
    u8((uint8_t)(value & 0xFF));
    u8((uint8_t)(value >> 8));
  }
  void u32(uint32_t value) {
    u16((uint16_t)(value & 0xFFFF));
    u16((uint16_t)(value >> 16));
  }
  void bytes(const uint8_t* src, size_t count) {
    for (size_t i = 0; i < count; i++) {
      u8(src[i]);
    }
  }
  void name(const char* text) {
    size_t count = 0;
    while (count < guard::NETWORK_NAME_SIZE - 1 && text[count] != 0) {
      count++;
    }
    u8((uint8_t)count);
    bytes((const uint8_t*)text, count);
  }

  size_t length() const { return _fits ? _len : 0; }   // 0: it did not fit

private:
  uint8_t* _dest;
  size_t _size;
  size_t _len;
  bool _fits;
};

// Reads from a buffer and never beyond it: what is missing reads as zero and makes the
// whole thing "not intact".
class Reader {
public:
  Reader(const uint8_t* src, size_t len) : _src(src), _len(len), _at(0), _intact(true) { }

  uint8_t u8() {
    if (_at < _len) {
      return _src[_at++];
    }
    _intact = false;
    return 0;
  }
  int8_t i8() { return (int8_t)u8(); }
  uint16_t u16() {
    uint16_t low = u8();
    return (uint16_t)(low | ((uint16_t)u8() << 8));
  }
  uint32_t u32() {
    uint32_t low = u16();
    return low | ((uint32_t)u16() << 16);
  }
  void bytes(uint8_t* dest, size_t count) {
    for (size_t i = 0; i < count; i++) {
      dest[i] = u8();
    }
  }
  void name(char* dest) {   // NETWORK_NAME_SIZE bytes
    memset(dest, 0, guard::NETWORK_NAME_SIZE);
    size_t count = u8();
    if (count > guard::NETWORK_NAME_SIZE - 1) {
      _intact = false;
      return;
    }
    bytes((uint8_t*)dest, count);
  }
  void fail() { _intact = false; }

  bool intact() const { return _intact; }
  size_t position() const { return _at; }
  bool atEnd() const { return _at == _len; }

private:
  const uint8_t* _src;
  size_t _len;
  size_t _at;
  bool _intact;
};

uint16_t addUpTo16(uint16_t a, uint32_t b) {
  uint32_t sum = (uint32_t)a + b;
  return sum > 0xFFFF ? (uint16_t)0xFFFF : (uint16_t)sum;
}

uint32_t addUpTo32(uint32_t a, uint32_t b) {
  uint32_t sum = a + b;
  return sum < a ? 0xFFFFFFFFu : sum;
}

void copyName(char* dest, const char* src) {
  memcpy(dest, src, guard::NETWORK_NAME_SIZE);
  dest[guard::NETWORK_NAME_SIZE - 1] = 0;
}

/* ------------------------------- the guard's reports ------------------------------- */

void writeReport(Writer& out, const guard::DisconnectReport& report) {
  uint8_t count = report.count <= guard::DISCONNECT_BUCKETS ? report.count : (uint8_t)guard::DISCONNECT_BUCKETS;
  out.u8(count);
  out.u32(report.other_frames);
  out.i8(report.other_strongest_rssi);
  for (uint8_t i = 0; i < count; i++) {
    const guard::DisconnectBucket& bucket = report.buckets[i];
    out.bytes(bucket.network, 6);
    out.u8(bucket.channel);
    out.i8(bucket.strongest_rssi);
    out.u16(bucket.frames);
    out.u16(bucket.to_everyone);
    out.u16(bucket.deauth);
    out.u16(bucket.from_network);
    out.u16(bucket.repeats);
    out.u16(bucket.reason);
    out.u8((uint8_t)((bucket.reasons_differ ? 0x01 : 0) | (bucket.sequences_differ ? 0x02 : 0)));
    out.u16(bucket.sequence);
  }
}

void readReport(Reader& in, guard::DisconnectReport& report) {
  clearReport(report);
  uint8_t count = in.u8();
  if (count > guard::DISCONNECT_BUCKETS) {
    in.fail();
    return;
  }
  report.count = count;
  report.other_frames = in.u32();
  report.other_strongest_rssi = in.i8();
  for (uint8_t i = 0; i < count; i++) {
    guard::DisconnectBucket& bucket = report.buckets[i];
    in.bytes(bucket.network, 6);
    bucket.channel = in.u8();
    bucket.strongest_rssi = in.i8();
    bucket.frames = in.u16();
    bucket.to_everyone = in.u16();
    bucket.deauth = in.u16();
    bucket.from_network = in.u16();
    bucket.repeats = in.u16();
    bucket.reason = in.u16();
    uint8_t flags = in.u8();
    bucket.reasons_differ = (flags & 0x01) != 0;
    bucket.sequences_differ = (flags & 0x02) != 0;
    bucket.sequence = in.u16();
  }
}

void writeReport(Writer& out, const guard::NetworkReport& report) {
  out.u16(report.new_networks);
  out.u16(report.crowd_heard);
  out.bytes(report.new_per_channel, guard::NETWORK_CHANNEL_COUNT);
  out.i8(report.strongest_rssi);
  out.name(report.latest_name);

  out.u8(report.one_clock_id);
  out.u16(report.one_clock_now);
  out.u16(report.one_clock_recent);
  out.u16(report.one_clock_heard);
  out.u32(report.one_clock_total);
  out.i8(report.one_clock_rssi);
  out.u8(report.one_clock_channel);
  out.name(report.one_clock_name);

  out.u8(report.names_id);
  out.bytes(report.names_address, 6);
  out.u16(report.names_recent);
  out.u32(report.names_total);
  out.u16(report.names_heard);
  out.i8(report.names_rssi);
  out.u8(report.names_channel);
  out.name(report.names_examples[0]);
  out.name(report.names_examples[1]);
}

void readReport(Reader& in, guard::NetworkReport& report) {
  clearReport(report);
  report.new_networks = in.u16();
  report.crowd_heard = in.u16();
  in.bytes(report.new_per_channel, guard::NETWORK_CHANNEL_COUNT);
  report.strongest_rssi = in.i8();
  in.name(report.latest_name);

  report.one_clock_id = in.u8();
  report.one_clock_now = in.u16();
  report.one_clock_recent = in.u16();
  report.one_clock_heard = in.u16();
  report.one_clock_total = in.u32();
  report.one_clock_rssi = in.i8();
  report.one_clock_channel = in.u8();
  in.name(report.one_clock_name);

  report.names_id = in.u8();
  in.bytes(report.names_address, 6);
  report.names_recent = in.u16();
  report.names_total = in.u32();
  report.names_heard = in.u16();
  report.names_rssi = in.i8();
  report.names_channel = in.u8();
  in.name(report.names_examples[0]);
  in.name(report.names_examples[1]);
}

void writeReport(Writer& out, const guard::ToolReport& report) {
  out.u16(report.pwnagotchi_heard);
  out.bytes(report.pwnagotchi_unit, 6);
  out.name(report.pwnagotchi_name);
  out.i8(report.pwnagotchi_rssi);
  out.u8(report.pwnagotchi_channel);

  out.u16(report.own_heard);
  out.u8(report.own_tool);
  out.bytes(report.own_address, 6);
  out.name(report.own_name);
  out.i8(report.own_rssi);
  out.u8(report.own_channel);

  out.u16(report.standing_now);
  out.u16(report.standing_heard);
  out.u8(report.standing_tool);
  out.i8(report.standing_rssi);
  out.u8(report.standing_channel);
  out.name(report.standing_name);

  out.u16(report.numbered_heard);
  out.u8(report.numbered_tool);

  out.u16(report.listed_now);
  out.u16(report.listed_heard);
  out.u8(report.listed_tool);
  out.u8(report.listed_list);
  out.i8(report.listed_rssi);
  out.u8(report.listed_channel);
  out.name(report.listed_name);
}

void readReport(Reader& in, guard::ToolReport& report) {
  clearReport(report);
  report.pwnagotchi_heard = in.u16();
  in.bytes(report.pwnagotchi_unit, 6);
  in.name(report.pwnagotchi_name);
  report.pwnagotchi_rssi = in.i8();
  report.pwnagotchi_channel = in.u8();

  report.own_heard = in.u16();
  report.own_tool = in.u8();
  in.bytes(report.own_address, 6);
  in.name(report.own_name);
  report.own_rssi = in.i8();
  report.own_channel = in.u8();

  report.standing_now = in.u16();
  report.standing_heard = in.u16();
  report.standing_tool = in.u8();
  report.standing_rssi = in.i8();
  report.standing_channel = in.u8();
  in.name(report.standing_name);

  report.numbered_heard = in.u16();
  report.numbered_tool = in.u8();

  report.listed_now = in.u16();
  report.listed_heard = in.u16();
  report.listed_tool = in.u8();
  report.listed_list = in.u8();
  report.listed_rssi = in.i8();
  report.listed_channel = in.u8();
  in.name(report.listed_name);
}

// A finding of which nothing was heard is its count alone.
void writeFinding(Writer& out, const guard::WatchFinding& finding) {
  out.u16(finding.heard);
  if (finding.heard == 0) {
    return;
  }
  out.bytes(finding.address, 6);
  out.u8(finding.security);
  out.i8(finding.rssi);
  out.u8(finding.channel);
}

void readFinding(Reader& in, guard::WatchFinding& finding) {
  finding.heard = in.u16();
  if (finding.heard == 0) {
    return;   // (as clearReport() left it)
  }
  in.bytes(finding.address, 6);
  finding.security = in.u8();
  finding.rssi = in.i8();
  finding.channel = in.u8();
}

void writeReport(Writer& out, const guard::WatchReport& report) {
  for (int i = 0; i < guard::WATCH_CAPACITY; i++) {
    writeFinding(out, report.stranger[i]);
    writeFinding(out, report.weaker[i]);
    writeFinding(out, report.copied[i]);
    writeFinding(out, report.restarted[i]);
  }
}

void readReport(Reader& in, guard::WatchReport& report) {
  clearReport(report);
  for (int i = 0; i < guard::WATCH_CAPACITY; i++) {
    readFinding(in, report.stranger[i]);
    readFinding(in, report.weaker[i]);
    readFinding(in, report.copied[i]);
    readFinding(in, report.restarted[i]);
  }
}

}  // namespace

/* ------------------------------- how it looks on the line ------------------------------- */

size_t encodeRadioFrame(const det::Frame& frame, uint8_t* dest, size_t dest_size) {
  if (frame.len > det::MAX_FRAME_LEN) {
    return 0;
  }
  Writer out(dest, dest_size);
  out.u8(frame.transport);
  out.i8(frame.rssi);
  out.u8(frame.channel);
  out.bytes(frame.address, 6);
  out.u16(frame.len);
  out.bytes(frame.data, frame.len);
  return out.length();
}

bool decodeRadioFrame(const uint8_t* src, size_t len, det::Frame& dest) {
  Reader in(src, len);
  dest.transport = in.u8();
  dest.rssi = in.i8();
  dest.channel = in.u8();
  in.bytes(dest.address, 6);
  uint16_t data_len = in.u16();
  if (!in.intact() || data_len > det::MAX_FRAME_LEN || len - in.position() != data_len) {
    dest.len = 0;
    return false;
  }
  dest.len = data_len;
  in.bytes(dest.data, data_len);
  return true;
}

void encodeRadioCounters(const det::ScanCounters& counters, uint8_t dest[RADIO_COUNTERS_SIZE]) {
  Writer out(dest, RADIO_COUNTERS_SIZE);
  out.u32(counters.wifi_frames);
  out.u32(counters.wifi_beacons);
  for (int i = 0; i < det::WIFI_CHANNEL_COUNT; i++) {
    out.u32(counters.wifi_per_channel[i]);
  }
  out.u32(counters.dropped_frames);
  out.u16(counters.queue_capacity);
  out.u16(counters.queue_peak);
  out.u32(counters.channel_holds);
}

bool decodeRadioCounters(const uint8_t* src, size_t len, det::ScanCounters& dest) {
  dest = det::ScanCounters();
  if (len != RADIO_COUNTERS_SIZE) {
    return false;
  }
  Reader in(src, len);
  dest.wifi_frames = in.u32();
  dest.wifi_beacons = in.u32();
  for (int i = 0; i < det::WIFI_CHANNEL_COUNT; i++) {
    dest.wifi_per_channel[i] = in.u32();
  }
  dest.dropped_frames = in.u32();
  dest.queue_capacity = in.u16();
  dest.queue_peak = in.u16();
  dest.channel_holds = in.u32();
  return in.intact();
}

void clearReport(guard::DisconnectReport& report) {
  memset(&report, 0, sizeof(report));
  report.other_strongest_rssi = NO_SIGNAL;
}

void clearReport(guard::NetworkReport& report) {
  memset(&report, 0, sizeof(report));
  report.strongest_rssi = NO_SIGNAL;
  report.one_clock_rssi = NO_SIGNAL;
  report.names_rssi = NO_SIGNAL;
}

void clearReport(guard::ToolReport& report) {
  memset(&report, 0, sizeof(report));
  report.pwnagotchi_rssi = NO_SIGNAL;
  report.own_rssi = NO_SIGNAL;
  report.standing_rssi = NO_SIGNAL;
  report.listed_rssi = NO_SIGNAL;
}

void clearReport(guard::WatchReport& report) {
  memset(&report, 0, sizeof(report));
  for (int i = 0; i < guard::WATCH_CAPACITY; i++) {
    report.stranger[i].rssi = NO_SIGNAL;
    report.weaker[i].rssi = NO_SIGNAL;
    report.copied[i].rssi = NO_SIGNAL;
    report.restarted[i].rssi = NO_SIGNAL;
  }
}

/* ------------------------------- names of networks ------------------------------- */

size_t encodeNetworkNames(const guard::NetworkName* names, int count, uint8_t* dest, size_t dest_size) {
  if (count < 0 || count > NAMES_PER_MESSAGE) {
    return 0;
  }
  Writer out(dest, dest_size);
  out.u8((uint8_t)count);
  for (int i = 0; i < count; i++) {
    out.bytes(names[i].address, 6);
    out.u8(names[i].channel);
    out.name(names[i].name);
  }
  return out.length();
}

int decodeNetworkNames(const uint8_t* src, size_t len, guard::NetworkName* dest, int max_count) {
  Reader in(src, len);
  int count = in.u8();
  if (count > max_count || count > NAMES_PER_MESSAGE) {
    return -1;
  }
  for (int i = 0; i < count; i++) {
    in.bytes(dest[i].address, 6);
    dest[i].channel = in.u8();
    in.name(dest[i].name);
  }
  return in.intact() && in.atEnd() ? count : -1;
}

size_t encodeRadioReports(uint8_t kinds, const RadioReports& reports, uint8_t* dest, size_t dest_size) {
  Writer out(dest, dest_size);
  if ((kinds & REPORT_DISCONNECTS) != 0) {
    writeReport(out, reports.disconnects);
  }
  if ((kinds & REPORT_NETWORKS) != 0) {
    writeReport(out, reports.networks);
  }
  if ((kinds & REPORT_TOOLS) != 0) {
    writeReport(out, reports.tools);
  }
  if ((kinds & REPORT_WATCH) != 0) {
    writeReport(out, reports.watch);
  }
  return out.length();
}

bool decodeRadioReports(const uint8_t* src, size_t len, uint8_t kinds, RadioReports& dest) {
  Reader in(src, len);
  if ((kinds & REPORT_DISCONNECTS) != 0) {
    readReport(in, dest.disconnects);
  }
  if ((kinds & REPORT_NETWORKS) != 0) {
    readReport(in, dest.networks);
  }
  if ((kinds & REPORT_TOOLS) != 0) {
    readReport(in, dest.tools);
  }
  if ((kinds & REPORT_WATCH) != 0) {
    readReport(in, dest.watch);
  }
  return in.intact() && in.atEnd();
}

size_t encodeScanNetwork(const guard::ScanNetwork& network, uint8_t* dest, size_t dest_size) {
  Writer out(dest, dest_size);
  uint8_t kept = network.transmitter_count <= guard::WATCH_TRANSMITTERS ? network.transmitter_count
                                                                       : (uint8_t)guard::WATCH_TRANSMITTERS;
  out.name(network.name);
  out.u8(network.security);
  out.u8(network.channel);
  out.i8(network.rssi);
  out.u8(network.transmitter_count);
  out.u8(kept);
  for (uint8_t i = 0; i < kept; i++) {
    out.bytes(network.transmitters[i], 6);
  }
  return out.length();
}

size_t decodeScanNetwork(const uint8_t* src, size_t len, guard::ScanNetwork& dest) {
  memset(&dest, 0, sizeof(dest));
  Reader in(src, len);
  in.name(dest.name);
  dest.security = in.u8();
  dest.channel = in.u8();
  dest.rssi = in.i8();
  dest.transmitter_count = in.u8();
  uint8_t kept = in.u8();
  if (!in.intact() || kept > guard::WATCH_TRANSMITTERS || kept > dest.transmitter_count) {
    return 0;
  }
  for (uint8_t i = 0; i < kept; i++) {
    in.bytes(dest.transmitters[i], 6);
  }
  return in.intact() ? in.position() : 0;
}

/* ------------------------------ two radios heard: one report ------------------------------ */

void mergeReports(guard::DisconnectReport& into, const guard::DisconnectReport& other) {
  uint8_t other_count = other.count <= guard::DISCONNECT_BUCKETS ? other.count : (uint8_t)guard::DISCONNECT_BUCKETS;
  if (into.count > guard::DISCONNECT_BUCKETS) {
    into.count = guard::DISCONNECT_BUCKETS;
  }
  for (uint8_t i = 0; i < other_count; i++) {
    const guard::DisconnectBucket& heard = other.buckets[i];
    guard::DisconnectBucket* bucket = NULL;
    for (uint8_t k = 0; k < into.count; k++) {
      if (memcmp(into.buckets[k].network, heard.network, 6) == 0) {
        bucket = &into.buckets[k];
        break;
      }
    }
    if (bucket == NULL) {
      if (into.count < guard::DISCONNECT_BUCKETS) {
        into.buckets[into.count++] = heard;
      } else if (heard.frames > 0) {   // more networks hit than the table holds: counted as one lot
        if (into.other_frames == 0 || heard.strongest_rssi > into.other_strongest_rssi) {
          into.other_strongest_rssi = heard.strongest_rssi;
        }
        into.other_frames = addUpTo32(into.other_frames, heard.frames);
      }
      continue;
    }
    if (heard.strongest_rssi >= bucket->strongest_rssi) {
      bucket->strongest_rssi = heard.strongest_rssi;
      bucket->channel = heard.channel;
    }
    if (heard.frames > 0) {
      if (bucket->frames == 0) {
        bucket->sequence = heard.sequence;
        bucket->sequences_differ = heard.sequences_differ;
      } else if (heard.sequences_differ || heard.sequence != bucket->sequence) {
        bucket->sequences_differ = true;
      }
    }
    if (heard.reason != 0) {
      if (bucket->reason == 0) {
        bucket->reason = heard.reason;
      } else if (heard.reason != bucket->reason) {
        bucket->reasons_differ = true;
      }
    }
    bucket->reasons_differ = bucket->reasons_differ || heard.reasons_differ;
    bucket->frames = addUpTo16(bucket->frames, heard.frames);
    bucket->to_everyone = addUpTo16(bucket->to_everyone, heard.to_everyone);
    bucket->deauth = addUpTo16(bucket->deauth, heard.deauth);
    bucket->from_network = addUpTo16(bucket->from_network, heard.from_network);
    bucket->repeats = addUpTo16(bucket->repeats, heard.repeats);
  }
  if (other.other_frames > 0) {
    if (into.other_frames == 0 || other.other_strongest_rssi > into.other_strongest_rssi) {
      into.other_strongest_rssi = other.other_strongest_rssi;
    }
    into.other_frames = addUpTo32(into.other_frames, other.other_frames);
  }
}

// Group numbers 1...255 of one radio side, folded into 1...127 (the unit's own radio) or
// 129...255 (the other one); 0 stays "none".
static uint8_t ownNumber(uint8_t number) {
  return number == 0 ? 0 : (uint8_t)((number - 1) % 127 + 1);
}

static uint8_t otherNumber(uint8_t number) {
  return number == 0 ? 0 : (uint8_t)((number - 1) % 127 + 129);
}

void ownGroupNumbers(guard::NetworkReport& report) {
  report.one_clock_id = ownNumber(report.one_clock_id);
  report.names_id = ownNumber(report.names_id);
}

void mergeReports(guard::NetworkReport& into, const guard::NetworkReport& other) {
  if (other.new_networks > 0 && (into.new_networks == 0 || other.strongest_rssi > into.strongest_rssi)) {
    into.strongest_rssi = other.strongest_rssi;
  }
  into.new_networks = addUpTo16(into.new_networks, other.new_networks);
  into.crowd_heard = addUpTo16(into.crowd_heard, other.crowd_heard);
  for (int i = 0; i < guard::NETWORK_CHANNEL_COUNT; i++) {
    unsigned sum = (unsigned)into.new_per_channel[i] + other.new_per_channel[i];
    into.new_per_channel[i] = sum > 255 ? (uint8_t)255 : (uint8_t)sum;
  }
  if (into.latest_name[0] == 0 && other.latest_name[0] != 0) {
    copyName(into.latest_name, other.latest_name);
  }

  // the larger group of networks with one clock
  bool other_larger = other.one_clock_id != 0 &&
                      (into.one_clock_id == 0 || other.one_clock_now > into.one_clock_now ||
                       (other.one_clock_now == into.one_clock_now && other.one_clock_recent > into.one_clock_recent));
  if (other_larger) {
    into.one_clock_id = otherNumber(other.one_clock_id);
    into.one_clock_now = other.one_clock_now;
    into.one_clock_recent = other.one_clock_recent;
    into.one_clock_heard = other.one_clock_heard;
    into.one_clock_total = other.one_clock_total;
    into.one_clock_rssi = other.one_clock_rssi;
    into.one_clock_channel = other.one_clock_channel;
    copyName(into.one_clock_name, other.one_clock_name);
  }

  // the address with more names
  if (other.names_id != 0 && (into.names_id == 0 || other.names_recent > into.names_recent)) {
    into.names_id = otherNumber(other.names_id);
    memcpy(into.names_address, other.names_address, 6);
    into.names_recent = other.names_recent;
    into.names_total = other.names_total;
    into.names_heard = other.names_heard;
    into.names_rssi = other.names_rssi;
    into.names_channel = other.names_channel;
    copyName(into.names_examples[0], other.names_examples[0]);
    copyName(into.names_examples[1], other.names_examples[1]);
  }
}

void keepStandingOnly(guard::NetworkReport& report) {
  report.new_networks = 0;
  report.crowd_heard = 0;
  memset(report.new_per_channel, 0, sizeof(report.new_per_channel));
  report.strongest_rssi = NO_SIGNAL;
  report.latest_name[0] = 0;
  report.one_clock_heard = 0;
  report.names_heard = 0;
}

void mergeReports(guard::ToolReport& into, const guard::ToolReport& other) {
  if (other.pwnagotchi_heard > 0) {
    if (into.pwnagotchi_heard == 0 || other.pwnagotchi_rssi > into.pwnagotchi_rssi) {
      memcpy(into.pwnagotchi_unit, other.pwnagotchi_unit, 6);
      copyName(into.pwnagotchi_name, other.pwnagotchi_name);
      into.pwnagotchi_rssi = other.pwnagotchi_rssi;
      into.pwnagotchi_channel = other.pwnagotchi_channel;
    }
    into.pwnagotchi_heard = addUpTo16(into.pwnagotchi_heard, other.pwnagotchi_heard);
  }
  if (other.own_heard > 0) {
    if (into.own_heard == 0 || other.own_rssi > into.own_rssi) {
      into.own_tool = other.own_tool;
      memcpy(into.own_address, other.own_address, 6);
      copyName(into.own_name, other.own_name);
      into.own_rssi = other.own_rssi;
      into.own_channel = other.own_channel;
    }
    into.own_heard = addUpTo16(into.own_heard, other.own_heard);
  }

  // networks whose running number stands still: different ones on each radio
  if (other.standing_now > 0 || other.standing_heard > 0) {
    bool own_none = into.standing_now == 0 && into.standing_heard == 0;
    if (own_none || other.standing_rssi > into.standing_rssi) {
      into.standing_rssi = other.standing_rssi;
      into.standing_channel = other.standing_channel;
      if (other.standing_name[0] != 0 || own_none) {
        copyName(into.standing_name, other.standing_name);
      }
      if (other.standing_tool != guard::TOOL_NONE || own_none) {
        into.standing_tool = other.standing_tool;
      }
    } else if (into.standing_tool == guard::TOOL_NONE) {
      into.standing_tool = other.standing_tool;
    }
    into.standing_now = addUpTo16(into.standing_now, other.standing_now);
    into.standing_heard = addUpTo16(into.standing_heard, other.standing_heard);
  }

  if (other.numbered_heard > 0) {
    if (into.numbered_heard == 0) {
      into.numbered_tool = other.numbered_tool;
    }
    into.numbered_heard = addUpTo16(into.numbered_heard, other.numbered_heard);
  }

  // names from a tool's list: the list more names of which are on the air
  if (other.listed_now > into.listed_now) {
    into.listed_now = other.listed_now;
    into.listed_tool = other.listed_tool;
    into.listed_list = other.listed_list;
    into.listed_rssi = other.listed_rssi;
    into.listed_channel = other.listed_channel;
    copyName(into.listed_name, other.listed_name);
  }
  into.listed_heard = addUpTo16(into.listed_heard, other.listed_heard);
}

void keepStandingOnly(guard::ToolReport& report) {
  report.pwnagotchi_heard = 0;
  report.own_heard = 0;
  report.standing_heard = 0;
  report.numbered_heard = 0;
  report.listed_heard = 0;
}

static void mergeFinding(guard::WatchFinding& into, const guard::WatchFinding& other) {
  if (other.heard == 0) {
    return;
  }
  if (into.heard == 0 || other.rssi > into.rssi) {
    memcpy(into.address, other.address, 6);
    into.security = other.security;
    into.rssi = other.rssi;
    into.channel = other.channel;
  }
  into.heard = addUpTo16(into.heard, other.heard);
}

void mergeReports(guard::WatchReport& into, const guard::WatchReport& other) {
  for (int i = 0; i < guard::WATCH_CAPACITY; i++) {
    mergeFinding(into.stranger[i], other.stranger[i]);
    mergeFinding(into.weaker[i], other.weaker[i]);
    mergeFinding(into.copied[i], other.copied[i]);
    mergeFinding(into.restarted[i], other.restarted[i]);
  }
}

// The transmitters of 'other' join those of 'into': those of the louder network first.
static void joinNetwork(guard::ScanNetwork& into, const guard::ScanNetwork& other) {
  bool other_louder = other.rssi > into.rssi;
  const guard::ScanNetwork& first = other_louder ? other : into;
  const guard::ScanNetwork& second = other_louder ? into : other;

  uint8_t joined[guard::WATCH_TRANSMITTERS][6];
  uint8_t kept = 0;
  unsigned twice = 0;   // transmitters both heard
  for (int pass = 0; pass < 2; pass++) {
    const guard::ScanNetwork& from = pass == 0 ? first : second;
    uint8_t listed = from.transmitter_count <= guard::WATCH_TRANSMITTERS ? from.transmitter_count
                                                                         : (uint8_t)guard::WATCH_TRANSMITTERS;
    for (uint8_t i = 0; i < listed; i++) {
      bool known = false;
      for (uint8_t k = 0; k < kept; k++) {
        if (memcmp(joined[k], from.transmitters[i], 6) == 0) {
          known = true;
          break;
        }
      }
      if (known) {
        twice++;
      } else if (kept < guard::WATCH_TRANSMITTERS) {
        memcpy(joined[kept++], from.transmitters[i], 6);
      }
    }
  }
  unsigned total = (unsigned)into.transmitter_count + other.transmitter_count - twice;
  into.transmitter_count = total > 255 ? (uint8_t)255 : (uint8_t)total;
  memset(into.transmitters, 0, sizeof(into.transmitters));
  memcpy(into.transmitters, joined, (size_t)kept * 6);
  if (other.security < into.security) {
    into.security = other.security;   // as strong as its weakest transmitter
  }
  if (other_louder) {
    into.rssi = other.rssi;
    into.channel = other.channel;
  }
}

void mergeScans(guard::ScanList& into, const guard::ScanList& other) {
  if (into.count > guard::SCAN_NETWORKS) {
    into.count = guard::SCAN_NETWORKS;
  }
  uint8_t other_count = other.count <= guard::SCAN_NETWORKS ? other.count : (uint8_t)guard::SCAN_NETWORKS;
  uint8_t own_count = into.count;
  for (uint8_t i = 0; i < other_count; i++) {
    const guard::ScanNetwork& heard = other.networks[i];
    guard::ScanNetwork* same = NULL;
    for (uint8_t k = 0; k < own_count; k++) {
      if (strncmp(into.networks[k].name, heard.name, guard::NETWORK_NAME_SIZE) == 0) {
        same = &into.networks[k];
        break;
      }
    }
    if (same != NULL) {
      joinNetwork(*same, heard);
    } else if (into.count < guard::SCAN_NETWORKS) {
      into.networks[into.count++] = heard;
    } else {
      // the list is full: the weakest one in it makes room for a louder one
      guard::ScanNetwork* weakest = &into.networks[0];
      for (uint8_t k = 1; k < into.count; k++) {
        if (into.networks[k].rssi < weakest->rssi) {
          weakest = &into.networks[k];
        }
      }
      if (heard.rssi > weakest->rssi) {
        *weakest = heard;
      }
    }
  }
  // the loudest first (few entries: one that is out of place is moved up step by step)
  for (uint8_t i = 1; i < into.count; i++) {
    guard::ScanNetwork moved = into.networks[i];
    uint8_t k = i;
    while (k > 0 && into.networks[k - 1].rssi < moved.rssi) {
      into.networks[k] = into.networks[k - 1];
      k--;
    }
    into.networks[k] = moved;
  }
}

void addCounters(det::ScanCounters& into, const det::ScanCounters& other) {
  into.wifi_frames += other.wifi_frames;
  into.wifi_beacons += other.wifi_beacons;
  for (int i = 0; i < det::WIFI_CHANNEL_COUNT; i++) {
    into.wifi_per_channel[i] += other.wifi_per_channel[i];
  }
  into.dropped_frames += other.dropped_frames;
  into.channel_holds += other.channel_holds;
  if (other.queue_peak > into.queue_peak) {
    into.queue_peak = other.queue_peak;
  }
}

/* ----------------------------------- the Heltec's end ----------------------------------- */

RadioServer::RadioServer(det::ScanBackend& with_frames, det::ScanBackend& without_frames)
    : _with_frames(with_frames), _without_frames(without_frames), _line(NULL), _user(USER_NONE), _guard_on(false),
      _serial(0), _generation(0), _state_due(false), _baseline_taken(false), _counters_sent(false), _counters_at(0),
      _take_kinds(0), _empty_kinds(0), _fetched_kinds(0), _fetched_present(0), _scan_number(0),
      _scan_running(false), _scan_next(-1), _frame_held(false), _told_next(0) {
  _error[0] = 0;
  memset(&_watch, 0, sizeof(_watch));
  memset(&_scan, 0, sizeof(_scan));
  memset(_told, 0, sizeof(_told));
}

void RadioServer::release() {
  if (_scan_running) {
    _without_frames.finishNetworkScan(_scan);   // nobody waits for its list any more
  }
  if (_guard_on) {
    _without_frames.setGuardListening(false);
  }
  if (_user != USER_NONE) {
    radio(_user).stopWifi();
  }
  _user = USER_NONE;
  _guard_on = false;
  _serial = 0;
  _generation = 0;
  _state_due = false;
  _error[0] = 0;
  _baseline_taken = false;
  _counters_sent = false;
  _take_kinds = 0;
  _empty_kinds = 0;
  _fetched_kinds = 0;
  _fetched_present = 0;
  _scan_running = false;
  _scan_next = -1;
  _frame_held = false;
  memset(_told, 0, sizeof(_told));   // a unit that restarted knows no names: tell them anew
  _told_next = 0;
}

uint8_t RadioServer::stateFlags() const {
  uint8_t flags = 0;
  if (_user != USER_NONE) {
    flags |= RADIO_WIFI;
    if (_user == USER_WITH_FRAMES) {
      flags |= RADIO_FRAMES;
    }
    if (_guard_on) {
      flags |= RADIO_GUARD;
    }
  }
  return flags;
}

// Nothing counted before this moment is the unit's.
void RadioServer::dropWhatWasCounted(uint32_t now_millis) {
  _without_frames.takeDisconnects(_reports.disconnects);
  _without_frames.takeNetworks(_reports.networks, now_millis);
  _without_frames.takeTools(_reports.tools, now_millis);
  _without_frames.takeWatch(_reports.watch);
}

void RadioServer::carryOut(uint8_t flags, bool guard_anew, uint32_t now_millis) {
  bool wifi = (flags & RADIO_WIFI) != 0;
  bool guard = wifi && (flags & RADIO_GUARD) != 0;
  User target = !wifi ? USER_NONE : (flags & RADIO_FRAMES) != 0 ? USER_WITH_FRAMES : USER_WITHOUT_FRAMES;
  _error[0] = 0;

  if (_guard_on && (!guard || guard_anew)) {   // before the radio stops, should it stop
    if (_scan_running) {
      _without_frames.finishNetworkScan(_scan);
      _scan_running = false;
    }
    _without_frames.setGuardListening(false);
    _guard_on = false;
  }

  if (target != _user) {
    if (target != USER_NONE && !radio(target).startWifi()) {
      const char* why = radio(target).wifiError();
      strncpy(_error, why != NULL && why[0] != 0 ? why : "radio did not start", sizeof(_error) - 1);
      _error[sizeof(_error) - 1] = 0;
    } else {
      // the new user first, then the old one lets go: the radio itself never stops in between
      User was = _user;
      _user = target;
      if (was != USER_NONE) {
        radio(was).stopWifi();
      }
      if (_user != USER_WITH_FRAMES) {
        _frame_held = false;
      }
      if (_user != USER_NONE && !_baseline_taken) {
        radio(_user).readCounters(_baseline);
        _baseline_taken = true;
      }
      _counters_sent = false;
    }
  }

  if (guard && !_guard_on && _user != USER_NONE) {
    _without_frames.setGuardListening(true);
    _guard_on = true;
    // what was asked for before this moment is answered with nothing
    _empty_kinds |= _take_kinds;
    _take_kinds = 0;
    _fetched_present = 0;
    dropWhatWasCounted(now_millis);
  }
}

bool RadioServer::handle(const Frame& frame, uint32_t now_millis) {
  switch (frame.type) {
    case MSG_RADIO_WANT:
      if (frame.len >= 3) {
        bool guard_anew = frame.payload[2] != _generation;
        _serial = frame.payload[1];
        _generation = frame.payload[2];
        carryOut(frame.payload[0] & RADIO_ALL, guard_anew, now_millis);
        _state_due = true;
      }
      return true;
    case MSG_RADIO_TAKE:
      if (frame.len >= 2) {
        uint8_t kinds = frame.payload[0] & REPORT_ALL;
        if (_guard_on && frame.payload[1] == _generation) {
          _take_kinds |= kinds;
        } else {
          _empty_kinds |= kinds;   // asked of a time that is over: answered, with nothing
        }
      }
      return true;
    case MSG_RADIO_WATCH:
      if (guard::decodeWatchList(frame.payload, frame.len, _watch)) {
        _without_frames.setWatchList(_watch);
      }
      return true;
    case MSG_RADIO_CROWD:
      if (frame.len >= 1 && _guard_on) {
        _without_frames.newNetworkCrowd(frame.payload[0] != 0);
      }
      return true;
    case MSG_RADIO_SCAN:
      if (frame.len < 2) {
        return true;
      }
      if (frame.payload[0] != 0) {
        if (_scan_running) {
          _without_frames.finishNetworkScan(_scan);   // one that nobody finished
        }
        _scan_number = frame.payload[1];
        _scan_running = _guard_on && _without_frames.startNetworkScan();
        _scan_next = -1;
      } else if (frame.payload[1] == _scan_number) {
        if (_scan_running) {
          _without_frames.finishNetworkScan(_scan);
          _scan_running = false;
        } else {
          memset(&_scan, 0, sizeof(_scan));   // it never ran here: an empty list
        }
        if (_scan.count > guard::SCAN_NETWORKS) {
          _scan.count = guard::SCAN_NETWORKS;
        }
        _scan_next = 0;
      }
      return true;
    default:
      return false;
  }
}

bool RadioServer::sendState() {
  size_t error_len = strlen(_error);
  _buffer[0] = stateFlags();
  _buffer[1] = _serial;
  memcpy(&_buffer[2], _error, error_len);
  return _line->send(MSG_RADIO_STATE, _buffer, 2 + error_len);
}

bool RadioServer::sendReports(uint32_t now_millis) {
  if (_fetched_kinds == 0) {
    if (_take_kinds == 0 && _empty_kinds == 0) {
      return true;
    }
    uint8_t present = 0;
    if ((_take_kinds & REPORT_DISCONNECTS) != 0 && _without_frames.takeDisconnects(_reports.disconnects)) {
      present |= REPORT_DISCONNECTS;
    }
    if ((_take_kinds & REPORT_NETWORKS) != 0 && _without_frames.takeNetworks(_reports.networks, now_millis)) {
      present |= REPORT_NETWORKS;
    }
    if ((_take_kinds & REPORT_TOOLS) != 0 && _without_frames.takeTools(_reports.tools, now_millis)) {
      present |= REPORT_TOOLS;
    }
    if ((_take_kinds & REPORT_WATCH) != 0 && _without_frames.takeWatch(_reports.watch)) {
      present |= REPORT_WATCH;
    }
    _fetched_kinds = _take_kinds | _empty_kinds;
    _fetched_present = present;
    _take_kinds = 0;
    _empty_kinds = 0;
  }
  if ((_fetched_present & REPORT_DISCONNECTS) != 0 && !sendNames(now_millis)) {
    return false;   // tried again on the next pass; the names go ahead of the report
  }
  const size_t header = 3;
  while (_fetched_kinds != 0) {
    uint8_t answered = _fetched_kinds;
    uint8_t present = _fetched_present & answered;
    size_t len = present != 0 ? encodeRadioReports(present, _reports, &_buffer[header], sizeof(_buffer) - header) : 0;
    if (present != 0 && len == 0) {
      // too much for one message: one kind goes ahead by itself (all four at their largest
      // do not fit; any one does, and so do the three that are left)
      answered = (uint8_t)(answered & (uint8_t)(~answered + 1));   // its lowest bit
      present = _fetched_present & answered;
      len = present != 0 ? encodeRadioReports(present, _reports, &_buffer[header], sizeof(_buffer) - header) : 0;
      if (present != 0 && len == 0) {
        present = 0;   // (cannot happen: a single report always fits)
      }
    }
    _buffer[0] = _generation;
    _buffer[1] = answered;
    _buffer[2] = present;
    if (!_line->send(MSG_RADIO_REPORT, _buffer, header + len)) {
      return false;   // kept: tried again on the next pass
    }
    _fetched_kinds &= (uint8_t)~answered;
    _fetched_present &= (uint8_t)~answered;
  }
  return true;
}

// The names and channels of the networks the report of disconnect frames speaks of, as far
// as this radio heard them announce themselves, for the alerts the unit's guard writes.
// Each network once in a while: the unit keeps what it was told.
bool RadioServer::sendNames(uint32_t now_millis) {
  const guard::DisconnectReport& report = _reports.disconnects;
  guard::NetworkName names[NAMES_PER_MESSAGE];
  int count = 0;
  int marked[NAMES_PER_MESSAGE];
  for (int b = 0; b <= report.count; b++) {
    bool last = b == report.count;
    if (!last) {
      const uint8_t* network = report.buckets[b].network;
      bool told = false;
      for (int t = 0; t < NAMES_TOLD; t++) {
        if (_told[t].used && memcmp(_told[t].address, network, 6) == 0 &&
            now_millis - _told[t].at < NAME_RESEND_MILLIS) {
          told = true;
          break;
        }
      }
      guard::NetworkName known;
      if (!told && _without_frames.findNetworkName(network, known) &&
          (known.name[0] != 0 || known.channel != 0)) {
        marked[count] = b;
        names[count++] = known;
      }
    }
    if (count == NAMES_PER_MESSAGE || (last && count > 0)) {
      size_t len = encodeNetworkNames(names, count, _buffer, sizeof(_buffer));
      if (len == 0 || !_line->send(MSG_RADIO_NAMES, _buffer, len)) {
        return false;
      }
      for (int i = 0; i < count; i++) {   // told: remembered in the place told longest ago
        Told& place = _told[_told_next];
        _told_next = (_told_next + 1) % NAMES_TOLD;
        memcpy(place.address, report.buckets[marked[i]].network, 6);
        place.used = true;
        place.at = now_millis;
      }
      count = 0;
    }
  }
  return true;
}

bool RadioServer::sendScanParts() {
  const size_t header = 3;
  while (_scan_next >= 0) {
    size_t used = header;
    int next = _scan_next;
    uint8_t in_this_part = 0;
    while (next < _scan.count) {
      size_t len = encodeScanNetwork(_scan.networks[next], &_buffer[used], sizeof(_buffer) - used);
      if (len == 0) {
        break;   // the part is full
      }
      used += len;
      in_this_part++;
      next++;
    }
    bool last = next >= _scan.count;
    _buffer[0] = _scan_number;
    _buffer[1] = last ? 1 : 0;
    _buffer[2] = in_this_part;
    if (!_line->send(MSG_RADIO_SCAN_PART, _buffer, used)) {
      return false;
    }
    _scan_next = last ? -1 : next;
  }
  return true;
}

void RadioServer::sendFrames() {
  if (_user != USER_WITH_FRAMES) {
    return;
  }
  for (int i = 0; i < RADIO_FRAMES_PER_PASS; i++) {
    if (!_frame_held) {
      if (!_with_frames.pollFrame(_frame)) {
        return;
      }
      _frame_held = true;
    }
    size_t len = encodeRadioFrame(_frame, _buffer, sizeof(_buffer));
    if (len > 0 && !_line->send(MSG_RADIO_FRAME, _buffer, len)) {
      return;   // the line is busy: the frame waits here, the others in the radio's queue
    }
    _frame_held = false;
  }
}

void RadioServer::sendCounters(uint32_t now_millis) {
  if (_user == USER_NONE || (_counters_sent && now_millis - _counters_at < RADIO_COUNTERS_MILLIS)) {
    return;
  }
  det::ScanCounters counted;
  radio(_user).readCounters(counted);
  // since the radio began to listen for this unit; the radio's own counters never go back
  counted.wifi_frames -= _baseline.wifi_frames;
  counted.wifi_beacons -= _baseline.wifi_beacons;
  for (int i = 0; i < det::WIFI_CHANNEL_COUNT; i++) {
    counted.wifi_per_channel[i] -= _baseline.wifi_per_channel[i];
  }
  counted.dropped_frames -= _baseline.dropped_frames;
  counted.channel_holds -= _baseline.channel_holds;
  uint8_t message[RADIO_COUNTERS_SIZE];
  encodeRadioCounters(counted, message);
  _line->send(MSG_RADIO_COUNTERS, message, sizeof(message));
  _counters_sent = true;
  _counters_at = now_millis;
}

void RadioServer::pump(uint32_t now_millis) {
  if (_line == NULL) {
    return;
  }
  if (_user != USER_NONE) {
    radio(_user).loop(now_millis);
  }
  // in this order, and nothing overtakes what the line did not take yet
  if (_state_due) {
    if (!sendState()) {
      return;
    }
    _state_due = false;
  }
  if (!sendReports(now_millis) || !sendScanParts()) {
    return;
  }
  sendFrames();
  sendCounters(now_millis);
}

/* ------------------------------------ the unit's end ------------------------------------ */

RemoteRadio::RemoteRadio(det::Frame* frames, int frame_capacity)
    : _line(NULL), _in_session(false), _want(0), _sent_valid(false), _sent(0), _sent_generation(0), _serial(0),
      _generation(0), _state_known(false), _state(0), _state_serial(0), _frames(frames),
      _frame_capacity(frames != NULL && frame_capacity > 0 ? frame_capacity : 0), _frame_head(0), _frame_count(0),
      _frames_dropped(0), _counters_known(false), _take_wanted(0), _take_asked(0), _arrived(0), _watch_due(false),
      _crowd_count(0), _scan_state(SCAN_NONE), _scan_number(0) {
  _error[0] = 0;
  memset(&_watch, 0, sizeof(_watch));
  memset(&_scan, 0, sizeof(_scan));
}

void RemoteRadio::forgetTheSession() {
  _sent_valid = false;
  _sent = 0;
  _state_known = false;
  _state = 0;
  _error[0] = 0;
  _frame_head = 0;
  _frame_count = 0;
  _counters_known = false;
  _take_wanted = 0;
  _take_asked = 0;
  _arrived = 0;
  _watch_due = false;
  _crowd_count = 0;
  _scan_state = SCAN_NONE;
}

void RemoteRadio::sessionBegan() {
  forgetTheSession();
  _in_session = true;
}

void RemoteRadio::sessionEnded() {
  forgetTheSession();
  _in_session = false;
}

bool RemoteRadio::send(uint8_t type, const uint8_t* payload, size_t len) {
  return _line != NULL && _line->send(type, payload, len);
}

void RemoteRadio::want(uint8_t flags) {
  flags &= RADIO_ALL;
  if ((flags & RADIO_WIFI) == 0) {
    flags = 0;
  }
  if ((flags & RADIO_GUARD) != 0 && (_want & RADIO_GUARD) == 0) {
    _generation++;      // what was counted for the guard before is not for this time
    _arrived = 0;
    _take_wanted = 0;
  }
  if ((flags & RADIO_FRAMES) != (_want & RADIO_FRAMES)) {
    _frame_head = 0;    // switched on: nothing old is handed out; switched off: nobody fetches
    _frame_count = 0;
  }
  _want = flags;
}

bool RemoteRadio::listening() const {
  if (!_in_session || !_sent_valid || !_state_known) {
    return false;
  }
  if ((_want & RADIO_WIFI) == 0 || (_state & RADIO_WIFI) == 0) {
    return false;
  }
  if ((_want & RADIO_GUARD) != 0 && (_state & RADIO_GUARD) == 0) {
    return false;   // it does not count for the guard (yet): the band is not in its hands
  }
  // An answer that is still on its way is waited for: the radio listens meanwhile.
  bool answered = _sent == _want && _state_serial == _serial;
  if (answered && (_want & RADIO_FRAMES) != 0 && (_state & RADIO_FRAMES) == 0) {
    return false;
  }
  return true;
}

void RemoteRadio::pump(uint32_t now_millis) {
  (void)now_millis;
  if (!_in_session || _line == NULL) {
    return;
  }
  // in this order: a list, a crowd, a scan or a request never reaches the Heltec before the
  // word on what its radio is to do
  bool tell = _sent_valid ? (_sent != _want || _sent_generation != _generation) : _want != 0;
  if (tell) {
    uint8_t message[3] = { _want, (uint8_t)(_serial + 1), _generation };
    if (!send(MSG_RADIO_WANT, message, sizeof(message))) {
      return;
    }
    _serial++;
    _sent = _want;
    _sent_generation = _generation;
    _sent_valid = true;
  }
  if (!_sent_valid) {
    return;   // nothing was asked of the other radio in this session
  }
  if (_watch_due && (_want & RADIO_GUARD) != 0) {
    uint8_t blob[guard::WATCH_BLOB_SIZE];
    guard::encodeWatchList(_watch, blob);
    if (!send(MSG_RADIO_WATCH, blob, sizeof(blob))) {
      return;
    }
    _watch_due = false;
  }
  while (_crowd_count > 0) {
    if (!send(MSG_RADIO_CROWD, &_crowds[0], 1)) {
      return;
    }
    _crowd_count--;
    memmove(&_crowds[0], &_crowds[1], (size_t)_crowd_count);
  }
  if (_scan_state == SCAN_START_DUE || _scan_state == SCAN_FINISH_DUE) {
    bool start = _scan_state == SCAN_START_DUE;
    uint8_t message[2] = { (uint8_t)(start ? 1 : 0), _scan_number };
    if (!send(MSG_RADIO_SCAN, message, sizeof(message))) {
      return;
    }
    _scan_state = start ? SCAN_RUNNING : SCAN_LIST_AWAITED;
  }
  // One request at a time: what comes back is "since the last one". And never for a kind
  // whose report is here and was not taken yet: the next one would take its place.
  uint8_t ask = _take_wanted & (uint8_t)~_arrived;
  if (ask != 0 && _take_asked == 0 && (_want & RADIO_GUARD) != 0 && _state_known && (_state & RADIO_GUARD) != 0) {
    uint8_t message[2] = { ask, _generation };
    if (!send(MSG_RADIO_TAKE, message, sizeof(message))) {
      return;
    }
    _take_asked = ask;
    _take_wanted &= (uint8_t)~ask;
  }
}

bool RemoteRadio::handle(const Frame& frame) {
  switch (frame.type) {
    case MSG_RADIO_STATE:
      if (frame.len >= 2) {
        _state = frame.payload[0] & RADIO_ALL;
        _state_serial = frame.payload[1];
        _state_known = true;
        size_t len = (size_t)frame.len - 2;
        if (len > sizeof(_error) - 1) {
          len = sizeof(_error) - 1;
        }
        memcpy(_error, &frame.payload[2], len);
        _error[len] = 0;
      }
      return true;
    case MSG_RADIO_FRAME:
      if ((_want & RADIO_FRAMES) == 0) {
        return true;   // nobody fetches frames now
      }
      if (_frame_count >= _frame_capacity) {
        _frames_dropped++;
      } else if (decodeRadioFrame(frame.payload, frame.len, _frames[(_frame_head + _frame_count) % _frame_capacity])) {
        _frame_count++;
      }
      return true;
    case MSG_RADIO_COUNTERS: {
      det::ScanCounters counted;
      if (decodeRadioCounters(frame.payload, frame.len, counted)) {
        _counters = counted;
        _counters_known = true;
      }
      return true;
    }
    case MSG_RADIO_REPORT:
      if (frame.len >= 3) {
        uint8_t answered = frame.payload[1] & REPORT_ALL;
        uint8_t present = frame.payload[2] & answered;
        _take_asked &= (uint8_t)~answered;
        if (frame.payload[0] == _generation && (_want & RADIO_GUARD) != 0 && present != 0) {
          if (decodeRadioReports(&frame.payload[3], (size_t)frame.len - 3, present, _reports)) {
            _arrived |= present;
          } else {
            _arrived &= (uint8_t)~present;   // damaged: what stands there now is nobody's report
          }
        }
      }
      return true;
    case MSG_RADIO_SCAN_PART:
      if (frame.len >= 3 && frame.payload[0] == _scan_number && _scan_state == SCAN_LIST_AWAITED) {
        size_t at = 3;
        for (uint8_t i = 0; i < frame.payload[2]; i++) {
          guard::ScanNetwork network;
          size_t len = decodeScanNetwork(&frame.payload[at], (size_t)frame.len - at, network);
          if (len == 0) {
            break;   // damaged: what came before it counts
          }
          at += len;
          if (_scan.count < guard::SCAN_NETWORKS) {
            _scan.networks[_scan.count++] = network;
          }
        }
        if ((frame.payload[1] & 0x01) != 0) {
          _scan_state = SCAN_LIST_HERE;
        }
      }
      return true;
    case MSG_RADIO_NAMES: {
      guard::NetworkName names[NAMES_PER_MESSAGE];
      int count = decodeNetworkNames(frame.payload, frame.len, names, NAMES_PER_MESSAGE);
      for (int i = 0; i < count; i++) {   // (-1, damaged: none taken)
        _names.put(names[i]);
      }
      return true;
    }
    default:
      return false;
  }
}

bool RemoteRadio::pollFrame(det::Frame& dest) {
  if (_frame_count == 0) {
    return false;
  }
  const det::Frame& slot = _frames[_frame_head];
  memcpy(&dest, &slot, offsetof(det::Frame, data) + slot.len);   // only the used part
  _frame_head = (_frame_head + 1) % _frame_capacity;
  _frame_count--;
  return true;
}

bool RemoteRadio::readCounters(det::ScanCounters& dest) const {
  if (!_counters_known) {
    return false;
  }
  dest = _counters;
  return true;
}

// Has a report of this kind arrived? Either way the next one is asked for.
uint8_t RemoteRadio::take(uint8_t kind) {
  uint8_t here = _arrived & kind;
  _arrived &= (uint8_t)~kind;
  if ((_want & RADIO_GUARD) != 0) {
    _take_wanted |= kind;
  }
  return here;
}

const guard::DisconnectReport* RemoteRadio::takeDisconnects() {
  return take(REPORT_DISCONNECTS) != 0 ? &_reports.disconnects : NULL;
}

const guard::NetworkReport* RemoteRadio::takeNetworks() {
  return take(REPORT_NETWORKS) != 0 ? &_reports.networks : NULL;
}

const guard::ToolReport* RemoteRadio::takeTools() {
  return take(REPORT_TOOLS) != 0 ? &_reports.tools : NULL;
}

const guard::WatchReport* RemoteRadio::takeWatch() {
  return take(REPORT_WATCH) != 0 ? &_reports.watch : NULL;
}

void RemoteRadio::setWatchList(const guard::WatchList& list) {
  _watch = list;
  _watch_due = true;
}

void RemoteRadio::newNetworkCrowd(bool was_a_flood) {
  if (!_in_session || (_want & RADIO_GUARD) == 0) {
    return;
  }
  if (_crowd_count >= RADIO_CROWDS_HELD) {   // (the line was blocked for a long time: the oldest goes)
    _crowd_count--;
    memmove(&_crowds[0], &_crowds[1], (size_t)_crowd_count);
  }
  _crowds[_crowd_count++] = was_a_flood ? 1 : 0;
}

void RemoteRadio::startScan() {
  _scan_number++;   // parts of an earlier scan that are still on their way are not of this one
  _scan.count = 0;
  _scan_state = _in_session ? SCAN_START_DUE : SCAN_NONE;
}

bool RemoteRadio::closeScan() {
  switch (_scan_state) {
    case SCAN_NONE:
    case SCAN_LIST_HERE:
      return true;
    case SCAN_START_DUE:
      _scan_state = SCAN_NONE;   // the Heltec never heard of it: there is no list to wait for
      return true;
    case SCAN_RUNNING:
      _scan_state = SCAN_FINISH_DUE;
      return false;
    default:
      return false;   // the list is on its way
  }
}

const guard::ScanList* RemoteRadio::finishScan() {
  bool here = _scan_state == SCAN_LIST_HERE;
  _scan_state = SCAN_NONE;
  return here ? &_scan : NULL;
}

/* ------------------------------------ the two as one ------------------------------------ */

RadioPair::RadioPair(det::ScanBackend& own, RemoteRadio& other)
    : _own(own), _other(other), _wifi(false), _frames(false), _guard(false), _other_listens(false),
      _surroundings_changed(false), _frame_turn(false), _other_scans(false), _networks_standing_known(false),
      _tools_standing_known(false) {
}

void RadioPair::tellOther() {
  uint8_t flags = 0;
  if (_wifi) {
    flags = RADIO_WIFI;
    if (_frames) {
      flags |= RADIO_FRAMES;
    }
    if (_guard) {
      flags |= RADIO_GUARD;
    }
  }
  _other.want(flags);
}

// Who has the 2.4 GHz band: looked at whenever the modules come by.
void RadioPair::arrange() {
  bool listens = _wifi && _other.listening();
  if (listens == _other_listens) {
    return;
  }
  _other_listens = listens;
  _own.leave24GhzToAnother(listens);
  if (_guard) {
    _surroundings_changed = true;   // the radio that takes the band over knows none of its networks
  }
  if (!listens) {
    _networks_standing_known = false;
    _tools_standing_known = false;
  }
}

bool RadioPair::startWifi() {
  if (!_own.startWifi()) {
    return false;
  }
  _wifi = true;
  tellOther();
  arrange();
  return true;
}

void RadioPair::stopWifi() {
  _wifi = false;
  tellOther();
  arrange();
  _own.stopWifi();
}

void RadioPair::loop(uint32_t now_millis) {
  _own.loop(now_millis);
  arrange();
}

void RadioPair::readCounters(det::ScanCounters& dest) const {
  _own.readCounters(dest);
  det::ScanCounters other;
  if (_other.readCounters(other)) {
    addCounters(dest, other);
  }
  dest.dropped_frames += _other.framesDropped();
}

bool RadioPair::pollFrame(det::Frame& dest) {
  arrange();
  _frame_turn = !_frame_turn;   // in turns: neither radio's frames wait behind a crowd of the other's
  if (_frame_turn) {
    return _other.pollFrame(dest) || _own.pollFrame(dest);
  }
  return _own.pollFrame(dest) || _other.pollFrame(dest);
}

void RadioPair::setFrameQueue(bool on) {
  _frames = on;
  _own.setFrameQueue(on);
  tellOther();
}

void RadioPair::setGuardListening(bool on) {
  _guard = on;
  _own.setGuardListening(on);
  tellOther();
  _networks_standing_known = false;
  _tools_standing_known = false;
  if (!on) {
    _surroundings_changed = false;
  }
}

bool RadioPair::takeDisconnects(guard::DisconnectReport& dest) {
  arrange();
  bool own = _own.takeDisconnects(dest);
  if (!own) {
    clearReport(dest);
  }
  const guard::DisconnectReport* other = _other.takeDisconnects();
  if (other != NULL) {
    mergeReports(dest, *other);
  }
  return own || other != NULL;
}

bool RadioPair::takeNetworks(guard::NetworkReport& dest, uint32_t now_millis) {
  bool own = _own.takeNetworks(dest, now_millis);
  if (own) {
    ownGroupNumbers(dest);
  } else {
    clearReport(dest);
  }
  const guard::NetworkReport* other = _other.takeNetworks();
  if (other != NULL) {
    mergeReports(dest, *other);
    _networks_standing = *other;
    keepStandingOnly(_networks_standing);
    _networks_standing_known = true;
    return true;
  }
  if (_networks_standing_known && _other_listens) {
    mergeReports(dest, _networks_standing);   // no news from there: its groups are as they were
    return true;
  }
  return own;
}

bool RadioPair::takeTools(guard::ToolReport& dest, uint32_t now_millis) {
  bool own = _own.takeTools(dest, now_millis);
  if (!own) {
    clearReport(dest);
  }
  const guard::ToolReport* other = _other.takeTools();
  if (other != NULL) {
    mergeReports(dest, *other);
    _tools_standing = *other;
    keepStandingOnly(_tools_standing);
    _tools_standing_known = true;
    return true;
  }
  if (_tools_standing_known && _other_listens) {
    mergeReports(dest, _tools_standing);
    return true;
  }
  return own;
}

bool RadioPair::takeWatch(guard::WatchReport& dest) {
  bool own = _own.takeWatch(dest);
  if (!own) {
    clearReport(dest);
  }
  const guard::WatchReport* other = _other.takeWatch();
  if (other != NULL) {
    mergeReports(dest, *other);
  }
  return own || other != NULL;
}

void RadioPair::newNetworkCrowd(bool was_a_flood) {
  _own.newNetworkCrowd(was_a_flood);
  _other.newNetworkCrowd(was_a_flood);
}

void RadioPair::setWatchList(const guard::WatchList& list) {
  _own.setWatchList(list);
  _other.setWatchList(list);
}

bool RadioPair::startNetworkScan() {
  if (!_own.startNetworkScan()) {
    return false;
  }
  _other_scans = _other_listens;
  if (_other_scans) {
    _other.startScan();
  }
  return true;
}

bool RadioPair::closeNetworkScan() {
  bool own_closed = _own.closeNetworkScan();
  bool other_closed = !_other_scans || _other.closeScan();
  return own_closed && other_closed;
}

void RadioPair::finishNetworkScan(guard::ScanList& dest) {
  _own.finishNetworkScan(dest);
  if (_other_scans) {
    _other_scans = false;
    const guard::ScanList* other = _other.finishScan();
    if (other != NULL) {
      mergeScans(dest, *other);
    }
  }
}

bool RadioPair::surroundingsChanged() {
  bool changed = _surroundings_changed;
  _surroundings_changed = false;
  return changed;
}

}  // namespace unitlink
