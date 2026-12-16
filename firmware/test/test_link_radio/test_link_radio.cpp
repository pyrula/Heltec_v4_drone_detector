#include <gtest/gtest.h>

#include <cstring>
#include <deque>
#include <random>
#include <string>
#include <vector>

#include "../../src/detector/RadioShare.h"
#include "../../src/unit_link/LinkRadio.h"

// The Heltec's radio as a second receiver of the detector unit: how its data look on the
// line, how what two radios heard becomes one report, and the way of the frames and the
// counters. (The guard on top of the two radios: test_guard. The two boards with their
// sessions: test_link.)

namespace {

void fillName(char* dest, char letter, size_t len = guard::NETWORK_NAME_SIZE - 1) {
  memset(dest, 0, guard::NETWORK_NAME_SIZE);
  memset(dest, letter, len);
}

void fillAddress(uint8_t* dest, uint8_t last) {
  const uint8_t address[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, last };
  memcpy(dest, address, 6);
}

det::Frame wifiFrame(uint8_t channel, uint8_t tag, uint16_t len = 60) {
  det::Frame frame;
  memset(&frame, 0, sizeof(frame));
  frame.transport = det::TRANSPORT_WIFI;
  frame.rssi = (int8_t)(-40 - tag);
  frame.channel = channel;
  fillAddress(frame.address, tag);
  frame.len = len;
  for (uint16_t i = 0; i < len; i++) {
    frame.data[i] = (uint8_t)(tag + i);
  }
  return frame;
}

// Reports with every field in use and every text at its longest: the most there can be on the line.
guard::DisconnectReport fullDisconnects() {
  guard::DisconnectReport report;
  unitlink::clearReport(report);
  report.count = guard::DISCONNECT_BUCKETS;
  report.other_frames = 0x01020304;
  report.other_strongest_rssi = -77;
  for (int i = 0; i < guard::DISCONNECT_BUCKETS; i++) {
    guard::DisconnectBucket& bucket = report.buckets[i];
    fillAddress(bucket.network, (uint8_t)i);
    bucket.channel = (uint8_t)(1 + i);
    bucket.strongest_rssi = (int8_t)(-30 - i);
    bucket.frames = (uint16_t)(1000 + i);
    bucket.to_everyone = (uint16_t)(900 + i);
    bucket.deauth = (uint16_t)(800 + i);
    bucket.from_network = (uint16_t)(700 + i);
    bucket.repeats = (uint16_t)(600 + i);
    bucket.reason = (uint16_t)(0x0100 + i);
    bucket.reasons_differ = i % 2 == 0;
    bucket.sequence = (uint16_t)(0xABC0 + i);
    bucket.sequences_differ = i % 3 == 0;
  }
  return report;
}

guard::NetworkReport fullNetworks() {
  guard::NetworkReport report;
  unitlink::clearReport(report);
  report.new_networks = 0xFFFF;
  report.crowd_heard = 0xFFFE;
  for (int i = 0; i < guard::NETWORK_CHANNEL_COUNT; i++) {
    report.new_per_channel[i] = (uint8_t)(200 + i);
  }
  report.strongest_rssi = -31;
  fillName(report.latest_name, 'L');
  report.one_clock_id = 200;
  report.one_clock_now = 1234;
  report.one_clock_recent = 2345;
  report.one_clock_heard = 3456;
  report.one_clock_total = 0x11223344;
  report.one_clock_rssi = -42;
  report.one_clock_channel = 13;
  fillName(report.one_clock_name, 'C');
  report.names_id = 77;
  fillAddress(report.names_address, 0x99);
  report.names_recent = 4567;
  report.names_total = 0x55667788;
  report.names_heard = 5678;
  report.names_rssi = -53;
  report.names_channel = 11;
  fillName(report.names_examples[0], 'A');
  fillName(report.names_examples[1], 'B');
  return report;
}

guard::ToolReport fullTools() {
  guard::ToolReport report;
  unitlink::clearReport(report);
  report.pwnagotchi_heard = 111;
  fillAddress(report.pwnagotchi_unit, 0x01);
  fillName(report.pwnagotchi_name, 'P');
  report.pwnagotchi_rssi = -61;
  report.pwnagotchi_channel = 1;
  report.own_heard = 222;
  report.own_tool = 3;
  fillAddress(report.own_address, 0x02);
  fillName(report.own_name, 'O');
  report.own_rssi = -62;
  report.own_channel = 6;
  report.standing_now = 333;
  report.standing_heard = 444;
  report.standing_tool = 2;
  report.standing_rssi = -63;
  report.standing_channel = 11;
  fillName(report.standing_name, 'S');
  report.numbered_heard = 555;
  report.numbered_tool = 1;
  report.listed_now = 666;
  report.listed_heard = 777;
  report.listed_tool = 2;
  report.listed_list = 1;
  report.listed_rssi = -64;
  report.listed_channel = 13;
  fillName(report.listed_name, 'R');
  return report;
}

guard::WatchReport fullWatch() {
  guard::WatchReport report;
  unitlink::clearReport(report);
  for (int i = 0; i < guard::WATCH_CAPACITY; i++) {
    guard::WatchFinding* const findings[3] = { &report.stranger[i], &report.weaker[i], &report.copied[i] };
    for (int k = 0; k < 3; k++) {
      findings[k]->heard = (uint16_t)(100 * (k + 1) + i);
      fillAddress(findings[k]->address, (uint8_t)(16 * k + i));
      findings[k]->security = (uint8_t)k;
      findings[k]->rssi = (int8_t)(-50 - 3 * k - i);
      findings[k]->channel = (uint8_t)(1 + 5 * k);
    }
  }
  return report;
}

unitlink::RadioReports fullReports() {
  unitlink::RadioReports reports;
  reports.disconnects = fullDisconnects();
  reports.networks = fullNetworks();
  reports.tools = fullTools();
  reports.watch = fullWatch();
  return reports;
}

guard::ScanNetwork scanNetwork(const char* name, int8_t rssi, uint8_t channel, uint8_t security,
                               std::vector<uint8_t> transmitters) {
  guard::ScanNetwork network;
  memset(&network, 0, sizeof(network));
  snprintf(network.name, sizeof(network.name), "%s", name);
  network.rssi = rssi;
  network.channel = channel;
  network.security = security;
  network.transmitter_count = (uint8_t)transmitters.size();
  for (size_t i = 0; i < transmitters.size() && i < guard::WATCH_TRANSMITTERS; i++) {
    fillAddress(network.transmitters[i], transmitters[i]);
  }
  return network;
}

const size_t REPORT_ROOM = unitlink::MAX_PAYLOAD - 3;   // a message less the three bytes in front of the reports

}  // namespace

/* ------------------------------- how it looks on the line ------------------------------- */

TEST(LinkRadioWire, AFrameComesBackAsItWent) {
  for (uint16_t len : { (uint16_t)0, (uint16_t)1, (uint16_t)60, (uint16_t)det::MAX_FRAME_LEN }) {
    det::Frame frame = wifiFrame(149, 7, len);
    uint8_t message[unitlink::MAX_PAYLOAD];
    size_t encoded = unitlink::encodeRadioFrame(frame, message, sizeof(message));
    ASSERT_EQ(unitlink::RADIO_FRAME_HEADER + len, encoded);

    det::Frame back;
    memset(&back, 0xEE, sizeof(back));
    ASSERT_TRUE(unitlink::decodeRadioFrame(message, encoded, back));
    EXPECT_EQ(frame.transport, back.transport);
    EXPECT_EQ(frame.rssi, back.rssi);
    EXPECT_EQ(frame.channel, back.channel);
    EXPECT_EQ(0, memcmp(frame.address, back.address, 6));
    ASSERT_EQ(len, back.len);
    EXPECT_EQ(0, memcmp(frame.data, back.data, len));
  }
}

TEST(LinkRadioWire, AFrameAtItsLongestFitsOneMessageAndWhatIsNotAFrameIsRefused) {
  ASSERT_LE(unitlink::RADIO_FRAME_HEADER + det::MAX_FRAME_LEN, unitlink::MAX_PAYLOAD);

  det::Frame frame = wifiFrame(6, 3, 100);
  uint8_t message[unitlink::MAX_PAYLOAD];
  size_t encoded = unitlink::encodeRadioFrame(frame, message, sizeof(message));
  EXPECT_EQ(0u, unitlink::encodeRadioFrame(frame, message, encoded - 1));   // no room for it
  frame.len = det::MAX_FRAME_LEN + 1;
  EXPECT_EQ(0u, unitlink::encodeRadioFrame(frame, message, sizeof(message)));   // not a frame

  det::Frame back;
  for (size_t len = 0; len < encoded; len++) {
    std::vector<uint8_t> cut(message, message + len);   // its own block: reading beyond it is caught
    EXPECT_FALSE(unitlink::decodeRadioFrame(cut.data(), cut.size(), back)) << len;
  }
  std::vector<uint8_t> longer(message, message + encoded);
  longer.push_back(0);
  EXPECT_FALSE(unitlink::decodeRadioFrame(longer.data(), longer.size(), back));
  // a length that claims more than a frame can hold
  message[9] = 0xFF;
  message[10] = 0xFF;
  EXPECT_FALSE(unitlink::decodeRadioFrame(message, encoded, back));
}

TEST(LinkRadioWire, TheCountersComeBackAsTheyWent) {
  det::ScanCounters counted;
  counted.wifi_frames = 0x01020304;
  counted.wifi_beacons = 0x00FFEEDD;
  for (int i = 0; i < det::WIFI_CHANNEL_COUNT; i++) {
    counted.wifi_per_channel[i] = 100000u * (uint32_t)(i + 1);
  }
  counted.dropped_frames = 17;
  counted.queue_capacity = 256;
  counted.queue_peak = 99;
  counted.channel_holds = 123456;
  uint8_t message[unitlink::RADIO_COUNTERS_SIZE];
  unitlink::encodeRadioCounters(counted, message);

  det::ScanCounters back;
  ASSERT_TRUE(unitlink::decodeRadioCounters(message, sizeof(message), back));
  EXPECT_EQ(counted.wifi_frames, back.wifi_frames);
  EXPECT_EQ(counted.wifi_beacons, back.wifi_beacons);
  for (int i = 0; i < det::WIFI_CHANNEL_COUNT; i++) {
    EXPECT_EQ(counted.wifi_per_channel[i], back.wifi_per_channel[i]);
  }
  EXPECT_EQ(17u, back.dropped_frames);
  EXPECT_EQ(256, back.queue_capacity);
  EXPECT_EQ(99, back.queue_peak);
  EXPECT_EQ(123456u, back.channel_holds);
  EXPECT_EQ(0u, back.ble_adverts);   // not its business
  EXPECT_FALSE(back.wifi_5ghz);

  EXPECT_FALSE(unitlink::decodeRadioCounters(message, sizeof(message) - 1, back));
}

TEST(LinkRadioWire, TheGuardsReportsComeBackAsTheyWent) {
  unitlink::RadioReports reports = fullReports();
  std::vector<uint8_t> message(2048);
  size_t encoded = unitlink::encodeRadioReports(unitlink::REPORT_ALL, reports, message.data(), message.size());
  ASSERT_GT(encoded, 0u);
  message.resize(encoded);

  unitlink::RadioReports back;
  memset(&back, 0xEE, sizeof(back));
  ASSERT_TRUE(unitlink::decodeRadioReports(message.data(), message.size(), unitlink::REPORT_ALL, back));
  EXPECT_EQ(0, memcmp(&reports.disconnects, &back.disconnects, sizeof(back.disconnects)));
  EXPECT_EQ(0, memcmp(&reports.networks, &back.networks, sizeof(back.networks)));
  EXPECT_EQ(0, memcmp(&reports.tools, &back.tools, sizeof(back.tools)));
  EXPECT_EQ(0, memcmp(&reports.watch, &back.watch, sizeof(back.watch)));

  // each kind by itself, and reports in which nothing was heard
  for (uint8_t kind : { unitlink::REPORT_DISCONNECTS, unitlink::REPORT_NETWORKS, unitlink::REPORT_TOOLS,
                        unitlink::REPORT_WATCH }) {
    unitlink::RadioReports empty;
    unitlink::clearReport(empty.disconnects);
    unitlink::clearReport(empty.networks);
    unitlink::clearReport(empty.tools);
    unitlink::clearReport(empty.watch);
    uint8_t one[unitlink::MAX_PAYLOAD];
    size_t len = unitlink::encodeRadioReports(kind, empty, one, sizeof(one));
    ASSERT_GT(len, 0u);
    EXPECT_LT(len, 60u) << "a report of nothing is short: kind " << (int)kind;
    unitlink::RadioReports empty_back;
    memset(&empty_back, 0xEE, sizeof(empty_back));
    ASSERT_TRUE(unitlink::decodeRadioReports(one, len, kind, empty_back));
    if (kind == unitlink::REPORT_WATCH) {
      EXPECT_EQ(0, memcmp(&empty.watch, &empty_back.watch, sizeof(empty.watch)));
    }
    if (kind == unitlink::REPORT_NETWORKS) {
      EXPECT_EQ(0, memcmp(&empty.networks, &empty_back.networks, sizeof(empty.networks)));
    }
  }
}

TEST(LinkRadioWire, TheLargestReportsNeedTwoMessagesAndNeverMore) {
  unitlink::RadioReports reports = fullReports();
  uint8_t message[unitlink::MAX_PAYLOAD];
  EXPECT_EQ(0u, unitlink::encodeRadioReports(unitlink::REPORT_ALL, reports, message, REPORT_ROOM));
  EXPECT_GT(unitlink::encodeRadioReports(unitlink::REPORT_DISCONNECTS, reports, message, REPORT_ROOM), 0u);
  uint8_t rest = unitlink::REPORT_NETWORKS | unitlink::REPORT_TOOLS | unitlink::REPORT_WATCH;
  EXPECT_GT(unitlink::encodeRadioReports(rest, reports, message, REPORT_ROOM), 0u);
}

TEST(LinkRadioWire, WhatIsNotAReportIsRefused) {
  unitlink::RadioReports reports = fullReports();
  std::vector<uint8_t> message(2048);
  size_t encoded = unitlink::encodeRadioReports(unitlink::REPORT_ALL, reports, message.data(), message.size());
  message.resize(encoded);

  unitlink::RadioReports back;
  for (size_t len = 0; len < encoded; len += 7) {
    std::vector<uint8_t> cut(message.begin(), message.begin() + (long)len);
    EXPECT_FALSE(unitlink::decodeRadioReports(cut.data(), cut.size(), unitlink::REPORT_ALL, back)) << len;
  }
  std::vector<uint8_t> longer(message);
  longer.push_back(0);
  EXPECT_FALSE(unitlink::decodeRadioReports(longer.data(), longer.size(), unitlink::REPORT_ALL, back));

  // more networks than the table holds
  std::vector<uint8_t> many(message);
  many[0] = guard::DISCONNECT_BUCKETS + 1;
  EXPECT_FALSE(unitlink::decodeRadioReports(many.data(), many.size(), unitlink::REPORT_ALL, back));
  // a name longer than a name can be
  uint8_t networks[unitlink::MAX_PAYLOAD];
  size_t len = unitlink::encodeRadioReports(unitlink::REPORT_NETWORKS, reports, networks, sizeof(networks));
  ASSERT_EQ(guard::NETWORK_NAME_SIZE - 1, networks[18]);   // the length of the first name
  networks[18] = guard::NETWORK_NAME_SIZE;
  EXPECT_FALSE(unitlink::decodeRadioReports(networks, len, unitlink::REPORT_NETWORKS, back));
}

TEST(LinkRadioWire, AnyBytesAreReadWithoutHarm) {
  std::mt19937 rng(20261214);
  for (int round = 0; round < 3000; round++) {
    std::vector<uint8_t> bytes(rng() % 600);   // its own block: reading beyond it is caught
    for (uint8_t& byte : bytes) {
      byte = (uint8_t)rng();
    }
    if (round % 3 == 0 && !bytes.empty()) {
      bytes[0] = (uint8_t)(rng() % (guard::DISCONNECT_BUCKETS + 1));   // gets further into the report
    }
    unitlink::RadioReports reports;
    uint8_t kinds = (uint8_t)(1 + rng() % unitlink::REPORT_ALL);
    unitlink::decodeRadioReports(bytes.data(), bytes.size(), kinds, reports);
    if ((kinds & unitlink::REPORT_DISCONNECTS) != 0) {
      EXPECT_LE(reports.disconnects.count, guard::DISCONNECT_BUCKETS);
    }
    if ((kinds & unitlink::REPORT_NETWORKS) != 0) {
      EXPECT_EQ(0, reports.networks.latest_name[guard::NETWORK_NAME_SIZE - 1]);
      EXPECT_EQ(0, reports.networks.one_clock_name[guard::NETWORK_NAME_SIZE - 1]);
      EXPECT_EQ(0, reports.networks.names_examples[1][guard::NETWORK_NAME_SIZE - 1]);
    }
    if ((kinds & unitlink::REPORT_TOOLS) != 0) {
      EXPECT_EQ(0, reports.tools.pwnagotchi_name[guard::NETWORK_NAME_SIZE - 1]);
      EXPECT_EQ(0, reports.tools.listed_name[guard::NETWORK_NAME_SIZE - 1]);
    }

    det::Frame frame;
    if (unitlink::decodeRadioFrame(bytes.data(), bytes.size(), frame)) {
      EXPECT_LE(frame.len, det::MAX_FRAME_LEN);
    }
    guard::ScanNetwork network;
    size_t read = unitlink::decodeScanNetwork(bytes.data(), bytes.size(), network);
    EXPECT_LE(read, bytes.size());
    EXPECT_EQ(0, network.name[guard::NETWORK_NAME_SIZE - 1]);
    det::ScanCounters counted;
    unitlink::decodeRadioCounters(bytes.data(), bytes.size(), counted);
  }
}

TEST(LinkRadioWire, NamesOfNetworksComeBackAsTheyWentAndDamageIsRefused) {
  guard::NetworkName names[unitlink::NAMES_PER_MESSAGE];
  memset(names, 0, sizeof(names));
  for (int i = 0; i < unitlink::NAMES_PER_MESSAGE; i++) {
    names[i].address[5] = (uint8_t)i;
    names[i].channel = (uint8_t)(i + 1);
    memset(names[i].name, 'a' + i, guard::NETWORK_NAME_SIZE - 1);   // the longest names there are
  }
  names[3].name[0] = 0;   // a hidden one
  uint8_t buffer[unitlink::MAX_PAYLOAD];
  size_t len = unitlink::encodeNetworkNames(names, unitlink::NAMES_PER_MESSAGE, buffer, sizeof(buffer));
  ASSERT_GT(len, 0u);   // a full message fits one frame
  guard::NetworkName back[unitlink::NAMES_PER_MESSAGE];
  ASSERT_EQ(unitlink::decodeNetworkNames(buffer, len, back, unitlink::NAMES_PER_MESSAGE), unitlink::NAMES_PER_MESSAGE);
  for (int i = 0; i < unitlink::NAMES_PER_MESSAGE; i++) {
    EXPECT_EQ(memcmp(back[i].address, names[i].address, 6), 0);
    EXPECT_EQ(back[i].channel, names[i].channel);
    EXPECT_STREQ(back[i].name, names[i].name);
  }
  EXPECT_EQ(unitlink::decodeNetworkNames(buffer, len - 1, back, unitlink::NAMES_PER_MESSAGE), -1);   // cut short
  EXPECT_EQ(unitlink::decodeNetworkNames(buffer, len, back, 2), -1);   // more than there is room for
  buffer[0] = 0xFF;
  EXPECT_EQ(unitlink::decodeNetworkNames(buffer, len, back, unitlink::NAMES_PER_MESSAGE), -1);
  EXPECT_EQ(unitlink::encodeNetworkNames(names, unitlink::NAMES_PER_MESSAGE + 1, buffer, sizeof(buffer)), 0u);
}

TEST(LinkRadioWire, ANetworkOfAScanComesBackAsItWent) {
  guard::ScanNetwork network = scanNetwork("Home", -48, 6, guard::SECURITY_WPA2, { 1, 2, 3 });
  uint8_t message[unitlink::SCAN_NETWORK_MAX];
  size_t encoded = unitlink::encodeScanNetwork(network, message, sizeof(message));
  ASSERT_GT(encoded, 0u);
  guard::ScanNetwork back;
  memset(&back, 0xEE, sizeof(back));
  ASSERT_EQ(encoded, unitlink::decodeScanNetwork(message, encoded, back));
  EXPECT_EQ(0, memcmp(&network, &back, sizeof(network)));
  for (size_t len = 0; len < encoded; len++) {
    std::vector<uint8_t> cut(message, message + len);
    EXPECT_EQ(0u, unitlink::decodeScanNetwork(cut.data(), cut.size(), back)) << len;
  }

  // the longest name and more transmitters heard than are kept: it still fits
  guard::ScanNetwork large = scanNetwork("", -70, 149, guard::SECURITY_OPEN, { 1, 2, 3, 4, 5, 6, 7, 8 });
  fillName(large.name, 'N');
  large.transmitter_count = 12;
  encoded = unitlink::encodeScanNetwork(large, message, sizeof(message));
  ASSERT_EQ(unitlink::SCAN_NETWORK_MAX, encoded);
  ASSERT_EQ(encoded, unitlink::decodeScanNetwork(message, encoded, back));
  EXPECT_EQ(0, memcmp(&large, &back, sizeof(large)));
  // a whole list in parts: at least five networks go into one message
  EXPECT_GE((unitlink::MAX_PAYLOAD - 3) / unitlink::SCAN_NETWORK_MAX, 5u);
}

/* ------------------------------ two radios heard: one report ------------------------------ */

TEST(LinkRadioMerge, DisconnectsAboutOneNetworkAreAddedUpAndTheLouderRadioSaysTheChannel) {
  guard::DisconnectReport own;
  unitlink::clearReport(own);
  own.count = 1;
  fillAddress(own.buckets[0].network, 1);
  own.buckets[0].channel = 10;
  own.buckets[0].strongest_rssi = -75;
  own.buckets[0].frames = 4;
  own.buckets[0].deauth = 4;
  own.buckets[0].reason = 7;
  own.buckets[0].sequence = 0x10;

  guard::DisconnectReport other;
  unitlink::clearReport(other);
  other.count = 2;
  fillAddress(other.buckets[0].network, 2);
  other.buckets[0].channel = 1;
  other.buckets[0].strongest_rssi = -60;
  other.buckets[0].frames = 3;
  fillAddress(other.buckets[1].network, 1);
  other.buckets[1].channel = 11;
  other.buckets[1].strongest_rssi = -40;
  other.buckets[1].frames = 6;
  other.buckets[1].deauth = 6;
  other.buckets[1].to_everyone = 2;
  other.buckets[1].repeats = 5;
  other.buckets[1].reason = 7;
  other.buckets[1].sequence = 0x10;

  unitlink::mergeReports(own, other);
  ASSERT_EQ(2, own.count);
  EXPECT_EQ(10, own.buckets[0].frames);
  EXPECT_EQ(10, own.buckets[0].deauth);
  EXPECT_EQ(2, own.buckets[0].to_everyone);
  EXPECT_EQ(5, own.buckets[0].repeats);
  EXPECT_EQ(11, own.buckets[0].channel);
  EXPECT_EQ(-40, own.buckets[0].strongest_rssi);
  EXPECT_FALSE(own.buckets[0].sequences_differ);   // one running number in all of them: a tool's mark
  EXPECT_FALSE(own.buckets[0].reasons_differ);
  EXPECT_EQ(3, own.buckets[1].frames);
  EXPECT_EQ(1, own.buckets[1].channel);

  // another number, another reason: noticed
  guard::DisconnectReport third;
  unitlink::clearReport(third);
  third.count = 1;
  fillAddress(third.buckets[0].network, 1);
  third.buckets[0].strongest_rssi = -90;
  third.buckets[0].frames = 1;
  third.buckets[0].reason = 3;
  third.buckets[0].sequence = 0x20;
  unitlink::mergeReports(own, third);
  EXPECT_EQ(11, own.buckets[0].frames);
  EXPECT_EQ(11, own.buckets[0].channel);   // the weaker reception says nothing about the channel
  EXPECT_TRUE(own.buckets[0].sequences_differ);
  EXPECT_TRUE(own.buckets[0].reasons_differ);
}

TEST(LinkRadioMerge, DisconnectsAboutMoreNetworksThanTheTableHoldsAreCountedAsOneLot) {
  guard::DisconnectReport own = fullDisconnects();   // sixteen networks
  own.other_frames = 0;
  guard::DisconnectReport other;
  unitlink::clearReport(other);
  other.count = 2;
  fillAddress(other.buckets[0].network, 0x80);   // a seventeenth
  other.buckets[0].frames = 9;
  other.buckets[0].strongest_rssi = -44;
  fillAddress(other.buckets[1].network, 3);      // one of the sixteen
  other.buckets[1].frames = 5;
  other.buckets[1].strongest_rssi = -99;
  other.other_frames = 20;
  other.other_strongest_rssi = -50;

  unitlink::mergeReports(own, other);
  EXPECT_EQ(guard::DISCONNECT_BUCKETS, own.count);
  EXPECT_EQ(29u, own.other_frames);
  EXPECT_EQ(-44, own.other_strongest_rssi);
  EXPECT_EQ(1003 + 5, own.buckets[3].frames);

  // counters stop at their largest value instead of starting over
  guard::DisconnectReport large;
  unitlink::clearReport(large);
  large.count = 1;
  fillAddress(large.buckets[0].network, 3);
  large.buckets[0].frames = 0xFFF0;
  unitlink::mergeReports(own, large);
  EXPECT_EQ(0xFFFF, own.buckets[3].frames);
}

TEST(LinkRadioMerge, NewNetworksAreAddedUpAndTheLargerGroupWithOneClockIsNamed) {
  guard::NetworkReport own;
  unitlink::clearReport(own);
  own.new_networks = 3;
  own.new_per_channel[0] = 3;
  own.strongest_rssi = -70;
  snprintf(own.latest_name, sizeof(own.latest_name), "Own");
  own.one_clock_id = 5;   // two names of one router: always there
  own.one_clock_now = 2;
  own.one_clock_recent = 2;
  own.one_clock_heard = 4;
  own.one_clock_total = 2;
  unitlink::ownGroupNumbers(own);
  EXPECT_EQ(5, own.one_clock_id);

  guard::NetworkReport other;
  unitlink::clearReport(other);
  other.new_networks = 25;
  other.crowd_heard = 7;
  other.new_per_channel[0] = 250;
  other.new_per_channel[10] = 9;
  other.strongest_rssi = -48;
  snprintf(other.latest_name, sizeof(other.latest_name), "Other");
  other.one_clock_id = 5;   // the same number, given out by another radio side: another group
  other.one_clock_now = 12;
  other.one_clock_recent = 12;
  other.one_clock_heard = 30;
  other.one_clock_total = 40;
  other.one_clock_rssi = -55;
  other.one_clock_channel = 1;
  snprintf(other.one_clock_name, sizeof(other.one_clock_name), "Fake-1");

  guard::NetworkReport joined = own;
  unitlink::mergeReports(joined, other);
  EXPECT_EQ(28, joined.new_networks);
  EXPECT_EQ(7, joined.crowd_heard);
  EXPECT_EQ(253, joined.new_per_channel[0]);
  EXPECT_EQ(9, joined.new_per_channel[10]);
  EXPECT_EQ(-48, joined.strongest_rssi);
  EXPECT_STREQ("Own", joined.latest_name);
  EXPECT_EQ(12, joined.one_clock_now);
  EXPECT_EQ(40u, joined.one_clock_total);
  EXPECT_STREQ("Fake-1", joined.one_clock_name);
  EXPECT_NE(5, joined.one_clock_id);
  EXPECT_GE(joined.one_clock_id, 129);   // never taken for a group of the unit's own radio

  // the flood stops: the group of the unit's own radio is the larger one again, under its own number
  other.one_clock_now = 0;
  other.one_clock_recent = 1;
  other.new_networks = 0;
  joined = own;
  unitlink::mergeReports(joined, other);
  EXPECT_EQ(5, joined.one_clock_id);
  EXPECT_EQ(2, joined.one_clock_now);
  EXPECT_EQ(-70, joined.strongest_rssi);   // the other radio heard no new network: its level says nothing

  // counters stop at their largest value
  other.new_networks = 0xFFFF;
  other.new_per_channel[0] = 255;
  joined = own;
  unitlink::mergeReports(joined, other);
  EXPECT_EQ(0xFFFF, joined.new_networks);
  EXPECT_EQ(255, joined.new_per_channel[0]);
}

TEST(LinkRadioMerge, GroupNumbersOfTheTwoRadiosNeverMeet) {
  for (int number = 1; number <= 255; number++) {
    guard::NetworkReport own;
    unitlink::clearReport(own);
    own.one_clock_id = (uint8_t)number;
    own.names_id = (uint8_t)number;
    unitlink::ownGroupNumbers(own);
    EXPECT_GE(own.one_clock_id, 1);
    EXPECT_LE(own.one_clock_id, 127);
    EXPECT_EQ(own.one_clock_id, own.names_id);

    guard::NetworkReport none;
    unitlink::clearReport(none);
    guard::NetworkReport other;
    unitlink::clearReport(other);
    other.one_clock_id = (uint8_t)number;
    other.one_clock_now = 1;
    other.names_id = (uint8_t)number;
    other.names_recent = 2;
    unitlink::mergeReports(none, other);
    EXPECT_GE(none.one_clock_id, 129);
    EXPECT_GE(none.names_id, 129);
  }
  guard::NetworkReport nothing;
  unitlink::clearReport(nothing);
  unitlink::ownGroupNumbers(nothing);
  EXPECT_EQ(0, nothing.one_clock_id);   // "no group" stays "no group"
  guard::NetworkReport also_nothing;
  unitlink::clearReport(also_nothing);
  unitlink::mergeReports(nothing, also_nothing);
  EXPECT_EQ(0, nothing.one_clock_id);
  EXPECT_EQ(0, nothing.names_id);
}

TEST(LinkRadioMerge, TheAddressWithMoreNamesIsNamed) {
  guard::NetworkReport own;
  unitlink::clearReport(own);
  guard::NetworkReport other;
  unitlink::clearReport(other);
  other.names_id = 3;
  fillAddress(other.names_address, 0x42);
  other.names_recent = 6;
  other.names_total = 9;
  other.names_heard = 2;
  other.names_rssi = -51;
  other.names_channel = 6;
  snprintf(other.names_examples[0], guard::NETWORK_NAME_SIZE, "Free WiFi");
  snprintf(other.names_examples[1], guard::NETWORK_NAME_SIZE, "Airport");

  unitlink::mergeReports(own, other);
  EXPECT_EQ(6, own.names_recent);
  EXPECT_EQ(9u, own.names_total);
  EXPECT_EQ(0x42, own.names_address[5]);
  EXPECT_STREQ("Airport", own.names_examples[1]);

  unitlink::keepStandingOnly(other);
  EXPECT_EQ(0, other.names_heard);     // how things stand, without what was counted
  EXPECT_EQ(6, other.names_recent);
}

TEST(LinkRadioMerge, TracesOfToolsAreJoined) {
  guard::ToolReport own;
  unitlink::clearReport(own);
  own.standing_now = 1;
  own.standing_heard = 2;
  own.standing_rssi = -80;
  own.standing_channel = 36;
  snprintf(own.standing_name, sizeof(own.standing_name), "Five");
  own.listed_now = 1;
  own.listed_heard = 1;
  own.listed_list = 2;

  guard::ToolReport other;
  unitlink::clearReport(other);
  other.pwnagotchi_heard = 3;
  fillAddress(other.pwnagotchi_unit, 0x10);
  snprintf(other.pwnagotchi_name, sizeof(other.pwnagotchi_name), "pwny");
  other.pwnagotchi_rssi = -58;
  other.pwnagotchi_channel = 6;
  other.standing_now = 3;
  other.standing_heard = 9;
  other.standing_tool = 2;
  other.standing_rssi = -50;
  other.standing_channel = 1;
  snprintf(other.standing_name, sizeof(other.standing_name), "Two");
  other.numbered_heard = 4;
  other.numbered_tool = 2;
  other.listed_now = 5;
  other.listed_heard = 10;
  other.listed_tool = 1;
  other.listed_list = 1;
  other.listed_rssi = -49;
  other.listed_channel = 1;
  snprintf(other.listed_name, sizeof(other.listed_name), "Never gonna");

  guard::ToolReport joined = own;
  unitlink::mergeReports(joined, other);
  EXPECT_EQ(3, joined.pwnagotchi_heard);
  EXPECT_STREQ("pwny", joined.pwnagotchi_name);
  EXPECT_EQ(6, joined.pwnagotchi_channel);
  EXPECT_EQ(4, joined.standing_now);   // different networks on each radio
  EXPECT_EQ(11, joined.standing_heard);
  EXPECT_EQ(2, joined.standing_tool);
  EXPECT_EQ(-50, joined.standing_rssi);
  EXPECT_EQ(1, joined.standing_channel);
  EXPECT_STREQ("Two", joined.standing_name);
  EXPECT_EQ(4, joined.numbered_heard);
  EXPECT_EQ(2, joined.numbered_tool);
  EXPECT_EQ(5, joined.listed_now);     // the list more names of which are on the air
  EXPECT_EQ(11, joined.listed_heard);
  EXPECT_EQ(1, joined.listed_list);
  EXPECT_STREQ("Never gonna", joined.listed_name);

  // nothing new from the other radio for a moment: its fake networks are still counted in
  unitlink::keepStandingOnly(other);
  joined = own;
  unitlink::mergeReports(joined, other);
  EXPECT_EQ(4, joined.standing_now);
  EXPECT_EQ(2, joined.standing_heard);   // ... but nothing of them was heard just now
  EXPECT_EQ(0, joined.pwnagotchi_heard);
  EXPECT_EQ(0, joined.numbered_heard);
}

TEST(LinkRadioMerge, FindingsAboutWatchedNetworksAreJoined) {
  guard::WatchReport own;
  unitlink::clearReport(own);
  own.stranger[1].heard = 2;
  fillAddress(own.stranger[1].address, 0x51);
  own.stranger[1].rssi = -70;
  own.stranger[1].channel = 44;
  own.stranger[1].security = guard::SECURITY_WPA2;

  guard::WatchReport other;
  unitlink::clearReport(other);
  other.stranger[1].heard = 5;
  fillAddress(other.stranger[1].address, 0x52);
  other.stranger[1].rssi = -40;
  other.stranger[1].channel = 6;
  other.stranger[1].security = guard::SECURITY_OPEN;
  other.copied[0].heard = 1;
  fillAddress(other.copied[0].address, 0x53);
  other.copied[0].rssi = -66;
  other.copied[0].channel = 11;

  unitlink::mergeReports(own, other);
  EXPECT_EQ(7, own.stranger[1].heard);
  EXPECT_EQ(0x52, own.stranger[1].address[5]);   // the louder one is told
  EXPECT_EQ(6, own.stranger[1].channel);
  EXPECT_EQ(guard::SECURITY_OPEN, own.stranger[1].security);
  EXPECT_EQ(1, own.copied[0].heard);
  EXPECT_EQ(11, own.copied[0].channel);
  EXPECT_EQ(0, own.weaker[2].heard);
}

TEST(LinkRadioMerge, TwoScansBecomeOneListLoudestFirst) {
  guard::ScanList own;
  memset(&own, 0, sizeof(own));
  own.count = 2;
  own.networks[0] = scanNetwork("Home", -70, 36, guard::SECURITY_WPA3, { 0x02 });
  own.networks[1] = scanNetwork("Cafe", -80, 149, guard::SECURITY_OPEN, { 0x09 });
  guard::ScanList other;
  memset(&other, 0, sizeof(other));
  other.count = 2;
  other.networks[0] = scanNetwork("Loud", -30, 1, guard::SECURITY_WPA2, { 0x07 });
  other.networks[1] = scanNetwork("Home", -48, 6, guard::SECURITY_WPA2, { 0x01, 0x02 });

  unitlink::mergeScans(own, other);
  ASSERT_EQ(3, own.count);
  EXPECT_STREQ("Loud", own.networks[0].name);
  EXPECT_STREQ("Home", own.networks[1].name);
  EXPECT_STREQ("Cafe", own.networks[2].name);
  const guard::ScanNetwork& home = own.networks[1];
  EXPECT_EQ(-48, home.rssi);
  EXPECT_EQ(6, home.channel);
  EXPECT_EQ(guard::SECURITY_WPA2, home.security);   // as strong as its weakest transmitter
  EXPECT_EQ(2, home.transmitter_count);             // one of the three was heard by both
  EXPECT_EQ(0x01, home.transmitters[0][5]);         // those of the louder radio first
  EXPECT_EQ(0x02, home.transmitters[1][5]);
}

TEST(LinkRadioMerge, AFullListKeepsTheLoudestNetworksOfBothScans) {
  guard::ScanList own;
  memset(&own, 0, sizeof(own));
  guard::ScanList other;
  memset(&other, 0, sizeof(other));
  for (int i = 0; i < guard::SCAN_NETWORKS; i++) {
    char name[16];
    snprintf(name, sizeof(name), "Own-%d", i);
    own.networks[own.count++] = scanNetwork(name, (int8_t)(-40 - 2 * i), 36, guard::SECURITY_WPA2, { (uint8_t)i });
    snprintf(name, sizeof(name), "Other-%d", i);
    other.networks[other.count++] =
        scanNetwork(name, (int8_t)(-41 - 2 * i), 6, guard::SECURITY_WPA2, { (uint8_t)(100 + i) });
  }
  unitlink::mergeScans(own, other);
  ASSERT_EQ(guard::SCAN_NETWORKS, own.count);
  for (int i = 0; i < guard::SCAN_NETWORKS; i++) {
    EXPECT_EQ(-40 - i, own.networks[i].rssi) << i;   // -40, -41, ... -55: the upper half of the 32
  }
  EXPECT_STREQ("Own-0", own.networks[0].name);
  EXPECT_STREQ("Other-0", own.networks[1].name);

  // a network with more transmitters than are kept: the count goes on, the list does not
  guard::ScanList one;
  memset(&one, 0, sizeof(one));
  one.count = 1;
  one.networks[0] = scanNetwork("Mesh", -50, 36, guard::SECURITY_WPA2, { 1, 2, 3, 4, 5, 6 });
  guard::ScanList two;
  memset(&two, 0, sizeof(two));
  two.count = 1;
  two.networks[0] = scanNetwork("Mesh", -60, 6, guard::SECURITY_WPA2, { 11, 12, 13, 14, 15, 16 });
  unitlink::mergeScans(one, two);
  ASSERT_EQ(1, one.count);
  EXPECT_EQ(12, one.networks[0].transmitter_count);
  EXPECT_EQ(6, one.networks[0].transmitters[5][5]);
  EXPECT_EQ(12, one.networks[0].transmitters[7][5]);
}

/* -------------------------------- frames and counters -------------------------------- */

namespace {

// A radio that hears what the test lets it hear.
class ScriptRadio : public det::ScanBackend {
public:
  bool can_start = true;
  bool wifi_on = false;
  int wifi_starts = 0;
  bool queue_on = false;
  bool left_24 = false;
  std::deque<det::Frame> queue;
  det::ScanCounters counted;

  bool startWifi() override {
    if (!can_start) {
      return false;
    }
    wifi_on = true;
    wifi_starts++;
    return true;
  }
  void stopWifi() override { wifi_on = false; }
  bool startBle() override { return true; }
  void stopBle() override { }
  const char* wifiError() const override { return can_start ? "" : "no radio"; }
  const char* bleError() const override { return ""; }
  void loop(uint32_t) override { }
  void readCounters(det::ScanCounters& dest) const override { dest = counted; }
  bool pollFrame(det::Frame& dest) override {
    if (queue.empty()) {
      return false;
    }
    dest = queue.front();
    queue.pop_front();
    return true;
  }
  void setFrameQueue(bool on) override {
    if (on && !queue_on) {
      queue.clear();   // switched on: starts empty
    }
    queue_on = on;
  }
  void leave24GhzToAnother(bool on) override { left_24 = on; }

  void hear(const det::Frame& frame) {
    if (!wifi_on) {
      return;
    }
    counted.wifi_frames++;
    if (frame.channel >= 1 && frame.channel <= det::WIFI_CHANNEL_COUNT) {
      counted.wifi_per_channel[frame.channel - 1]++;
    } else {
      counted.wifi_frames_5ghz++;
    }
    if (queue_on) {
      queue.push_back(frame);
    }
  }
};

struct Line : unitlink::RadioLine {
  std::deque<unitlink::Frame> on_the_way;
  bool blocked = false;

  bool send(uint8_t type, const uint8_t* payload, size_t len) override {
    if (blocked || len > unitlink::MAX_PAYLOAD) {
      return false;
    }
    unitlink::Frame frame;
    frame.type = type;
    frame.sequence = 0;
    frame.session = 1;
    frame.len = (uint16_t)len;
    memcpy(frame.payload, payload, len);
    on_the_way.push_back(frame);
    return true;
  }
};

// The detector's side of the unit, with the unit's own radio and the Heltec's behind it.
struct FrameRig {
  ScriptRadio heltec;
  det::RadioShare heltec_share{ heltec };
  det::RadioUser with_frames{ heltec_share, 0x04, true };
  det::RadioUser without_frames{ heltec_share, 0x08, false };
  unitlink::RadioServer server{ with_frames, without_frames };
  ScriptRadio own;
  std::vector<det::Frame> frame_room = std::vector<det::Frame>(8);
  unitlink::RemoteRadio remote{ frame_room.data(), 8 };
  unitlink::RadioPair pair{ own, remote };
  Line to_heltec;
  Line to_unit;
  uint32_t now = 1000;
  std::vector<det::Frame> fetched;
  bool detector_fetches = true;

  FrameRig() {
    server.attach(to_unit);
    remote.attach(to_heltec);
    remote.sessionBegan();
  }

  void run(uint32_t millis) {
    for (uint32_t passed = 0; passed < millis; passed += 5) {
      now += 5;
      while (!to_heltec.on_the_way.empty()) {
        server.handle(to_heltec.on_the_way.front(), now);
        to_heltec.on_the_way.pop_front();
      }
      server.pump(now);
      while (!to_unit.on_the_way.empty()) {
        remote.handle(to_unit.on_the_way.front());
        to_unit.on_the_way.pop_front();
      }
      pair.loop(now);
      det::Frame frame;
      while (detector_fetches && pair.pollFrame(frame)) {
        fetched.push_back(frame);
      }
      remote.pump(now);
    }
  }

  // the detector is switched on, as its user of the radio would do it
  void startDetector() {
    ASSERT_TRUE(pair.startWifi());
    pair.setFrameQueue(true);
    run(50);
  }

  std::string fetchedChannels() const {
    std::string all;
    for (const det::Frame& frame : fetched) {
      all += (all.empty() ? "" : " ") + std::to_string(frame.channel);
    }
    return all;
  }
};

}  // namespace

TEST(LinkRadioFrames, FramesOfBothRadiosReachTheDetector) {
  FrameRig rig;
  rig.startDetector();
  ASSERT_TRUE(rig.heltec.wifi_on);
  ASSERT_TRUE(rig.heltec.queue_on);
  ASSERT_TRUE(rig.own.left_24);

  det::Frame from_heltec = wifiFrame(6, 1, 200);
  rig.heltec.hear(from_heltec);
  rig.own.hear(wifiFrame(149, 2, 90));
  rig.run(50);
  ASSERT_EQ(2u, rig.fetched.size());
  const det::Frame& first = rig.fetched[0].channel == 6 ? rig.fetched[0] : rig.fetched[1];
  EXPECT_EQ(6, first.channel);
  EXPECT_EQ(from_heltec.rssi, first.rssi);
  ASSERT_EQ(200, first.len);
  EXPECT_EQ(0, memcmp(from_heltec.data, first.data, 200));
  EXPECT_EQ(0, memcmp(from_heltec.address, first.address, 6));
}

TEST(LinkRadioFrames, NeitherRadiosFramesWaitBehindACrowdOfTheOthers) {
  FrameRig rig;
  rig.startDetector();
  rig.detector_fetches = false;
  for (uint8_t i = 0; i < 6; i++) {
    rig.own.hear(wifiFrame(149, i));
    rig.heltec.hear(wifiFrame(6, i));
  }
  rig.run(100);   // all of them are on the unit now
  det::Frame frame;
  std::string order;
  for (int i = 0; i < 6 && rig.pair.pollFrame(frame); i++) {
    order += (order.empty() ? "" : " ") + std::to_string(frame.channel);
  }
  EXPECT_EQ("6 149 6 149 6 149", order);
}

TEST(LinkRadioFrames, TheHeltecHandsFramesOverOnlyWhileTheDetectorFetchesThem) {
  FrameRig rig;
  ASSERT_TRUE(rig.pair.startWifi());   // the guard alone: it fetches no frames
  rig.pair.setGuardListening(true);
  rig.run(50);
  ASSERT_TRUE(rig.heltec.wifi_on);
  EXPECT_FALSE(rig.heltec.queue_on);
  rig.heltec.hear(wifiFrame(6, 1));
  rig.run(50);
  EXPECT_TRUE(rig.fetched.empty());

  rig.pair.setFrameQueue(true);        // the detector joins
  rig.run(50);
  EXPECT_TRUE(rig.heltec.queue_on);
  EXPECT_EQ(1, rig.heltec.wifi_starts) << "the radio did not stop in between";
  rig.heltec.hear(wifiFrame(6, 2));
  rig.run(50);
  ASSERT_EQ(1u, rig.fetched.size());
  EXPECT_EQ(wifiFrame(6, 2).rssi, rig.fetched[0].rssi);

  rig.pair.setFrameQueue(false);       // ... and leaves
  rig.run(50);
  EXPECT_FALSE(rig.heltec.queue_on);
  EXPECT_TRUE(rig.heltec.wifi_on);
  EXPECT_EQ(1, rig.heltec.wifi_starts);
}

TEST(LinkRadioFrames, ALineThatIsBusyLosesNoFrameAndKeepsTheirOrder) {
  FrameRig rig;
  rig.startDetector();
  rig.to_unit.blocked = true;
  for (uint8_t i = 1; i <= 12; i++) {
    rig.heltec.hear(wifiFrame(i, i));
  }
  rig.run(500);
  EXPECT_TRUE(rig.fetched.empty());
  EXPECT_EQ(11u, rig.heltec.queue.size());   // one is in the server's hands, the others wait in the radio's queue
  rig.to_unit.blocked = false;
  rig.run(200);
  EXPECT_EQ("1 2 3 4 5 6 7 8 9 10 11 12", rig.fetchedChannels());
  EXPECT_EQ(0u, rig.remote.framesDropped());
}

TEST(LinkRadioFrames, FramesTheUnitHasNoRoomForAreCountedAsLost) {
  FrameRig rig;
  rig.startDetector();
  rig.detector_fetches = false;   // the unit's main loop is busy elsewhere
  for (uint8_t i = 1; i <= 12; i++) {
    rig.heltec.hear(wifiFrame(i, i));
  }
  rig.run(200);
  EXPECT_EQ(4u, rig.remote.framesDropped());   // room for eight
  det::ScanCounters counted;
  rig.pair.readCounters(counted);
  EXPECT_EQ(4u, counted.dropped_frames);
  rig.detector_fetches = true;
  rig.run(50);
  EXPECT_EQ("1 2 3 4 5 6 7 8", rig.fetchedChannels());
}

TEST(LinkRadioFrames, SwitchingTheDetectorOffAndOnHandsOutNothingOld) {
  FrameRig rig;
  rig.startDetector();
  rig.detector_fetches = false;
  rig.heltec.hear(wifiFrame(6, 1));
  rig.run(50);              // it waits on the unit
  rig.pair.setFrameQueue(false);
  rig.pair.stopWifi();
  rig.run(50);
  EXPECT_FALSE(rig.heltec.wifi_on);
  EXPECT_FALSE(rig.own.left_24);
  rig.detector_fetches = true;
  rig.startDetector();
  rig.run(100);
  EXPECT_TRUE(rig.fetched.empty());
  rig.heltec.hear(wifiFrame(11, 2));
  rig.run(50);
  EXPECT_EQ("11", rig.fetchedChannels());
}

TEST(LinkRadioFrames, ARadioThatDoesNotStartLeavesBothBandsToTheUnitsOwnAndSaysWhy) {
  FrameRig rig;
  rig.heltec.can_start = false;
  rig.startDetector();
  EXPECT_FALSE(rig.heltec.wifi_on);
  EXPECT_FALSE(rig.own.left_24);
  EXPECT_FALSE(rig.pair.otherListens());
  EXPECT_STREQ("no radio", rig.remote.error());
  rig.own.hear(wifiFrame(6, 1));   // heard by the unit's own radio, as before
  rig.run(50);
  EXPECT_EQ("6", rig.fetchedChannels());
}

TEST(LinkRadioCounters, WhatBothRadiosCountedIsAddedUpAndNeverGoesBack) {
  FrameRig rig;
  rig.heltec.wifi_on = true;   // the Heltec detected by itself before the unit came: its radio has counted
  for (int i = 0; i < 500; i++) {
    rig.heltec.hear(wifiFrame(1, 1));
  }
  rig.heltec.wifi_on = false;

  rig.startDetector();
  for (int i = 0; i < 30; i++) {
    rig.heltec.hear(wifiFrame(6, 1));
  }
  for (int i = 0; i < 20; i++) {
    rig.own.hear(wifiFrame(149, 2));
  }
  rig.run(unitlink::RADIO_COUNTERS_MILLIS + 100);
  det::ScanCounters counted;
  rig.pair.readCounters(counted);
  EXPECT_EQ(50u, counted.wifi_frames);         // of this session, not what the Heltec counted before
  EXPECT_EQ(30u, counted.wifi_per_channel[5]);
  EXPECT_EQ(0u, counted.wifi_per_channel[0]);
  EXPECT_EQ(20u, counted.wifi_frames_5ghz);

  // the detector is switched off and on again: the sum goes on from where it was
  rig.pair.setFrameQueue(false);
  rig.pair.stopWifi();
  rig.run(200);
  rig.startDetector();
  rig.pair.readCounters(counted);
  EXPECT_EQ(50u, counted.wifi_frames);
  for (int i = 0; i < 5; i++) {
    rig.heltec.hear(wifiFrame(6, 1));
  }
  rig.run(unitlink::RADIO_COUNTERS_MILLIS + 100);
  rig.pair.readCounters(counted);
  EXPECT_EQ(55u, counted.wifi_frames);
}
