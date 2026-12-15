#pragma once

#include <stddef.h>
#include <stdint.h>

#include "../detector/ScanBackend.h"
#include "LinkFrame.h"
#include "LinkStream.h"

// The Heltec's radio as a second receiver of the detector unit.
//
// A unit with one radio for both WiFi bands has 37 channels to visit and is on each of them
// only a small part of the time. The Heltec's radio stands idle meanwhile: its detection
// modules are paused while the unit works. Here the unit puts that radio to use. It tells the
// Heltec what to listen for; the Heltec listens in the 2.4 GHz band with the radio side it
// always had (det::ScanBackend: the frames that may carry something to detect, the counters,
// what the WiFi guard counts where the frames arrive) and hands all of it over; the unit's own
// radio keeps to the 5 GHz band and to Bluetooth. The detection modules run on the unit only,
// as before, and see one radio: RadioPair, which joins what both heard.
//
// What the Heltec's side counts for the guard is counted in its radio task, so it goes on
// while the Heltec's main loop stands still (5 to 7 s when MeshCore rewrites its contact
// file); the counts then arrive late, and none is lost. They are fetched on request, one
// request at a time: what the unit takes is always "since it last asked".
//
// A Heltec whose radio cannot listen (its WiFi is the link to the app), or one that knows
// nothing of this, simply never says that its radio listens: the unit's radio then stays in
// both bands, as before.
// No hardware dependencies.

namespace unitlink {

/* ----------------------------------- the messages ----------------------------------- */

const uint8_t MSG_RADIO_WANT = RELIABLE_FLAG | 0x50;     // unit -> host: what to listen for (bits), serial number, generation
const uint8_t MSG_RADIO_STATE = RELIABLE_FLAG | 0x51;    // host -> unit: what it does (bits), the serial number answered,
                                                         // then, when the radio did not start, why (text)
const uint8_t MSG_RADIO_FRAME = RELIABLE_FLAG | 0x52;    // host -> unit: a frame for the detector
const uint8_t MSG_RADIO_COUNTERS = 0x53;                 // host -> unit, once a second: what the radio counted
const uint8_t MSG_RADIO_TAKE = RELIABLE_FLAG | 0x54;     // unit -> host: the guard's counts asked for (bits), generation
const uint8_t MSG_RADIO_REPORT = RELIABLE_FLAG | 0x55;   // host -> unit: generation, counts answered (bits), of them
                                                         // those that follow (bits), then these
const uint8_t MSG_RADIO_WATCH = RELIABLE_FLAG | 0x56;    // unit -> host: the list of watched networks
const uint8_t MSG_RADIO_CROWD = RELIABLE_FLAG | 0x57;    // unit -> host: a new crowd of networks begins; was the last a flood (1)
const uint8_t MSG_RADIO_SCAN = RELIABLE_FLAG | 0x58;     // unit -> host: start (1) or finish (0) a scan, its number
const uint8_t MSG_RADIO_SCAN_PART = RELIABLE_FLAG | 0x59;   // host -> unit: number of the scan, last part (1), networks in
                                                            // this part, then these
const uint8_t MSG_RADIO_NAMES = RELIABLE_FLAG | 0x5A;   // host -> unit, ahead of a report of disconnect frames: the name
                                                        // and channel of networks it speaks of (count, then each)

const uint8_t RADIO_WIFI = 0x01;      // listen to WiFi
const uint8_t RADIO_FRAMES = 0x02;    // ... and hand over the frames for the detector
const uint8_t RADIO_GUARD = 0x04;     // ... and count for the WiFi guard
const uint8_t RADIO_ALL = RADIO_WIFI | RADIO_FRAMES | RADIO_GUARD;

const uint8_t REPORT_DISCONNECTS = 0x01;
const uint8_t REPORT_NETWORKS = 0x02;
const uint8_t REPORT_TOOLS = 0x04;
const uint8_t REPORT_WATCH = 0x08;
const uint8_t REPORT_ALL = REPORT_DISCONNECTS | REPORT_NETWORKS | REPORT_TOOLS | REPORT_WATCH;

const size_t RADIO_ERROR_SIZE = 48;            // why the other radio did not start, with its end mark
const uint32_t RADIO_COUNTERS_MILLIS = 1000;   // how often the Heltec says what its radio counted
const int RADIO_FRAMES_PER_PASS = 4;           // frames the Heltec hands over in one pass of its main loop
const int RADIO_CROWDS_HELD = 4;               // "a new crowd begins" kept for the line, in their order

/* ------------------------------- how it looks on the line ------------------------------- */

// Every number is written low byte first, a name as its length and its characters. The
// decoders take nothing for granted: whatever arrives, they stay within 'dest' and leave a
// text with its end mark. False: not what the encoder writes.

const size_t RADIO_FRAME_HEADER = 11;   // transport, rssi, channel, address (6), length (2)
size_t encodeRadioFrame(const det::Frame& frame, uint8_t* dest, size_t dest_size);   // 0: does not fit
bool decodeRadioFrame(const uint8_t* src, size_t len, det::Frame& dest);

// Of the counters: what a radio for WiFi in the 2.4 GHz band counts.
const size_t RADIO_COUNTERS_SIZE = 4 + 4 + 4 * det::WIFI_CHANNEL_COUNT + 4 + 2 + 2 + 4;
void encodeRadioCounters(const det::ScanCounters& counters, uint8_t dest[RADIO_COUNTERS_SIZE]);
bool decodeRadioCounters(const uint8_t* src, size_t len, det::ScanCounters& dest);

// What the guard's part of a radio side counted, all four kinds of it.
struct RadioReports {
  guard::DisconnectReport disconnects;
  guard::NetworkReport networks;
  guard::ToolReport tools;
  guard::WatchReport watch;
};

// As a radio side hands them out when nothing was heard.
void clearReport(guard::DisconnectReport& report);
void clearReport(guard::NetworkReport& report);
void clearReport(guard::ToolReport& report);
void clearReport(guard::WatchReport& report);

// The reports named by 'kinds', one after the other. Returns the length, 0 when they do not
// fit. All four at their largest do not fit one message; the disconnects alone do, and so
// do the other three together.
size_t encodeRadioReports(uint8_t kinds, const RadioReports& reports, uint8_t* dest, size_t dest_size);
bool decodeRadioReports(const uint8_t* src, size_t len, uint8_t kinds, RadioReports& dest);

// The names and channels of networks, for MSG_RADIO_NAMES: each one as its address, its channel
// and its name. Returns the length, 0 when they do not fit; the decoder returns how many it
// read, -1 when the message is damaged.
const int NAMES_PER_MESSAGE = 12;
size_t encodeNetworkNames(const guard::NetworkName* names, int count, uint8_t* dest, size_t dest_size);
int decodeNetworkNames(const uint8_t* src, size_t len, guard::NetworkName* dest, int max_count);
// A network the unit was told the name of is told again after this long, at the earliest.
const uint32_t NAME_RESEND_MILLIS = 300000;

const size_t SCAN_NETWORK_MAX = 1 + (guard::NETWORK_NAME_SIZE - 1) + 5 + guard::WATCH_TRANSMITTERS * 6;
size_t encodeScanNetwork(const guard::ScanNetwork& network, uint8_t* dest, size_t dest_size);   // 0: does not fit
// Returns the bytes read, 0 when it is not one.
size_t decodeScanNetwork(const uint8_t* src, size_t len, guard::ScanNetwork& dest);

/* ------------------------------ two radios heard: one report ------------------------------ */

// What 'other' counted is added to 'into'. The two radios listen on different channels, so
// what one of them counted the other did not.
void mergeReports(guard::DisconnectReport& into, const guard::DisconnectReport& other);
void mergeReports(guard::ToolReport& into, const guard::ToolReport& other);
void mergeReports(guard::WatchReport& into, const guard::WatchReport& other);

// A network report names the group of networks with one clock, and the address with many
// names, by a number each radio side gives out by itself. Before two reports are joined
// the numbers of the unit's own radio are moved into the lower half (ownGroupNumbers) and
// those of the other radio into the upper half (done by mergeReports), so that a group of
// one radio is never taken for one of the other. The report that is left names the larger
// group of the two, and the address with more names.
void ownGroupNumbers(guard::NetworkReport& report);
void mergeReports(guard::NetworkReport& into, const guard::NetworkReport& other);

// How things stand, without what was counted: for a moment in which a radio has no new
// report, so that its groups do not seem to have gone.
void keepStandingOnly(guard::NetworkReport& report);
void keepStandingOnly(guard::ToolReport& report);

// The networks of two scans in one list, the loudest first; a network both heard (one name)
// is one network with the transmitters of both.
void mergeScans(guard::ScanList& into, const guard::ScanList& other);

// The 2.4 GHz counters of 'other' are added to those of 'into'.
void addCounters(det::ScanCounters& into, const det::ScanCounters& other);

/* --------------------------------------- the line --------------------------------------- */

// The session, as much of it as is needed here.
class RadioLine {
public:
  virtual ~RadioLine() { }
  // False: not now (no session, or the queue of messages that must arrive is full).
  virtual bool send(uint8_t type, const uint8_t* payload, size_t len) = 0;
};

/* ----------------------------------- the Heltec's end ----------------------------------- */

// Lends the Heltec's radio to the unit: does what the unit asks for and hands over what the
// radio hears. It lives as long as the firmware and holds a few kilobytes of working space:
// put it into external RAM.
//
// It reaches the radio as two users of it (det::RadioUser): one that fetches frames and one
// that does not, and listens as the one or the other. The Heltec's own modules, paused while
// a unit works, are further users of the same radio and find it as they left it when the
// work comes back. release() must be called before they are resumed.
class RadioServer {
public:
  RadioServer(det::ScanBackend& with_frames, det::ScanBackend& without_frames);

  void attach(RadioLine& line) { _line = &line; }

  // A message of the session: true when it was one for the radio.
  bool handle(const Frame& frame, uint32_t now_millis);
  // Call on every pass of the main loop while a session is on.
  void pump(uint32_t now_millis);
  // The session is over, or about to begin: the radio is let go of, everything is forgotten.
  void release();

  bool listening() const { return _user != USER_NONE; }
  bool guardListening() const { return _guard_on; }
  // Why the radio did not start when the unit last asked for it; "" when it did.
  const char* error() const { return _error; }

private:
  enum User : uint8_t {
    USER_NONE = 0,
    USER_WITH_FRAMES,
    USER_WITHOUT_FRAMES,
  };

  det::ScanBackend& radio(User user) { return user == USER_WITH_FRAMES ? _with_frames : _without_frames; }
  void carryOut(uint8_t flags, bool guard_anew, uint32_t now_millis);
  void dropWhatWasCounted(uint32_t now_millis);
  uint8_t stateFlags() const;
  bool sendState();
  bool sendReports(uint32_t now_millis);
  bool sendNames(uint32_t now_millis);
  bool sendScanParts();
  void sendFrames();
  void sendCounters(uint32_t now_millis);

  det::ScanBackend& _with_frames;
  det::ScanBackend& _without_frames;
  RadioLine* _line;
  User _user;
  bool _guard_on;
  uint8_t _serial;          // of the request last carried out
  uint8_t _generation;
  bool _state_due;
  char _error[RADIO_ERROR_SIZE];
  bool _baseline_taken;
  det::ScanCounters _baseline;   // what the radio had counted when it first listened in this session
  bool _counters_sent;
  uint32_t _counters_at;

  uint8_t _take_kinds;      // asked for, not fetched from the radio yet
  uint8_t _empty_kinds;     // asked for while the guard's part is off: answered with nothing
  uint8_t _fetched_kinds;   // fetched (or to be answered with nothing), not sent yet
  uint8_t _fetched_present; // ... of them: those the radio did hand out
  RadioReports _reports;

  guard::WatchList _watch;
  guard::ScanList _scan;
  uint8_t _scan_number;
  bool _scan_running;
  int _scan_next;           // the next network of the list to send; -1: nothing to send

  bool _frame_held;         // a frame taken from the radio that the line did not take yet
  det::Frame _frame;
  uint8_t _buffer[MAX_PAYLOAD];

  // the networks whose names the unit was told lately
  static const int NAMES_TOLD = 16;
  struct Told {
    uint8_t address[6];
    bool used;
    uint32_t at;
  };
  Told _told[NAMES_TOLD];
  int _told_next;
};

/* ------------------------------------ the unit's end ------------------------------------ */

// The Heltec's radio, as the unit sees it. It only keeps what arrived and what is to be
// asked for; RadioPair decides what is done with it.
class RemoteRadio {
public:
  // 'frames': room for the frames that wait for the detector; must stay valid.
  RemoteRadio(det::Frame* frames, int frame_capacity);

  void attach(RadioLine& line) { _line = &line; }

  // From the unit's node: a session began or ended, a message arrived (true: it was one of
  // the radio's), and once on every pass of the main loop.
  void sessionBegan();
  void sessionEnded();
  bool handle(const Frame& frame);
  void pump(uint32_t now_millis);

  // What the other radio is to do: RADIO_... bits.
  void want(uint8_t flags);
  // The Heltec said that its radio listens, and counts for the guard when that is wanted:
  // the 2.4 GHz band is in its hands.
  bool listening() const;
  // Why it does not: "" while that is not known (nothing was asked for, or no answer yet).
  const char* error() const { return _error; }

  bool pollFrame(det::Frame& dest);
  bool readCounters(det::ScanCounters& dest) const;   // false: none have arrived
  uint32_t framesDropped() const { return _frames_dropped; }

  // A report that has arrived, or NULL; it stays valid until the next call of handle().
  // Either way the next one is asked for.
  const guard::DisconnectReport* takeDisconnects();
  const guard::NetworkReport* takeNetworks();
  const guard::ToolReport* takeTools();
  const guard::WatchReport* takeWatch();

  void setWatchList(const guard::WatchList& list);
  void newNetworkCrowd(bool was_a_flood);

  void startScan();
  // The listening time is over. True: the list is here (or there is no scan there).
  bool closeScan();
  // The list of the scan, or NULL when there is none; the scan is over either way.
  const guard::ScanList* finishScan();

  // What the Heltec told about a network's name and channel.
  bool findNetworkName(const uint8_t* address, guard::NetworkName& dest) const {
    return _names.find(address, dest);
  }

private:
  enum ScanState : uint8_t {
    SCAN_NONE = 0,
    SCAN_START_DUE,
    SCAN_RUNNING,
    SCAN_FINISH_DUE,
    SCAN_LIST_AWAITED,
    SCAN_LIST_HERE,
  };

  bool send(uint8_t type, const uint8_t* payload, size_t len);
  uint8_t take(uint8_t kind);
  void forgetTheSession();

  RadioLine* _line;
  bool _in_session;

  uint8_t _want;
  bool _sent_valid;         // the Heltec was told at least once in this session
  uint8_t _sent;
  uint8_t _sent_generation;
  uint8_t _serial;          // of the request last sent
  uint8_t _generation;      // counts the times the guard's part was switched on
  bool _state_known;
  uint8_t _state;           // what the Heltec last said its radio does
  uint8_t _state_serial;    // ... in answer to this request
  char _error[RADIO_ERROR_SIZE];

  det::Frame* _frames;
  int _frame_capacity;
  int _frame_head;
  int _frame_count;
  uint32_t _frames_dropped;

  bool _counters_known;
  det::ScanCounters _counters;

  uint8_t _take_wanted;     // reports to ask for
  uint8_t _take_asked;      // asked for, not answered yet
  uint8_t _arrived;         // reports in _reports that nobody took yet
  RadioReports _reports;

  bool _watch_due;
  guard::WatchList _watch;
  uint8_t _crowds[RADIO_CROWDS_HELD];
  int _crowd_count;

  ScanState _scan_state;
  uint8_t _scan_number;
  guard::ScanList _scan;

  guard::NetworkNames _names;   // kept across sessions: a network keeps its name
};

// The unit's own radio and the Heltec's, as one radio for the detection modules.
//
// While the Heltec's radio listens, the unit's own one leaves the 2.4 GHz band to it
// (det::ScanBackend::leave24GhzToAnother) and what both heard is joined here. While it
// does not - no session yet, a Heltec without such a radio, a radio that did not start -
// the unit's own radio does everything, as it did before. Whenever the bands change hands
// the guard is told that its surroundings changed: the radio that takes a band over knows
// none of the networks there.
class RadioPair : public det::ScanBackend {
public:
  RadioPair(det::ScanBackend& own, RemoteRadio& other);

  bool startWifi() override;
  void stopWifi() override;
  bool startBle() override { return _own.startBle(); }
  void stopBle() override { _own.stopBle(); }
  const char* wifiError() const override { return _own.wifiError(); }
  const char* bleError() const override { return _own.bleError(); }
  void loop(uint32_t now_millis) override;
  void readCounters(det::ScanCounters& dest) const override;
  bool pollFrame(det::Frame& dest) override;
  void setFrameQueue(bool on) override;
  void setGuardListening(bool on) override;
  bool takeDisconnects(guard::DisconnectReport& dest) override;
  bool takeNetworks(guard::NetworkReport& dest, uint32_t now_millis) override;
  void newNetworkCrowd(bool was_a_flood) override;
  void setWatchList(const guard::WatchList& list) override;
  bool startNetworkScan() override;
  bool closeNetworkScan() override;
  void finishNetworkScan(guard::ScanList& dest) override;
  bool takeWatch(guard::WatchReport& dest) override;
  bool takeTools(guard::ToolReport& dest, uint32_t now_millis) override;
  bool surroundingsChanged() override;
  bool findNetworkName(const uint8_t* address, guard::NetworkName& dest) override {
    return _own.findNetworkName(address, dest) || _other.findNetworkName(address, dest);
  }

  // The Heltec's radio has the 2.4 GHz band now.
  bool otherListens() const { return _other_listens; }

private:
  void tellOther();
  void arrange();

  det::ScanBackend& _own;
  RemoteRadio& _other;
  bool _wifi;
  bool _frames;
  bool _guard;
  bool _other_listens;         // as arrange() last found it
  bool _surroundings_changed;
  bool _frame_turn;            // whose frame is handed out first next time
  bool _other_scans;
  bool _networks_standing_known;
  guard::NetworkReport _networks_standing;   // how things last stood on the other radio
  bool _tools_standing_known;
  guard::ToolReport _tools_standing;
};

}  // namespace unitlink
