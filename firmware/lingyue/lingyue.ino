#include <Arduino.h>
#include <BLEDevice.h>
#include <BLEScan.h>
#include <BLEAdvertisedDevice.h>
#include <BLEClient.h>
#include <BLERemoteService.h>
#include <BLERemoteCharacteristic.h>
#include <BLERemoteDescriptor.h>
#include <map>
#include <vector>

static const char *TARGET_NAME = "LINGYUE-BLE";
static const char *TAG = "[LINGYUE]";

struct DevInfo {
  String name;
  String address;
  int rssi;
  uint8_t addrType;
};

static std::vector<DevInfo> devices;
static BLEClient *client = nullptr;
static bool autoConnect = true;
static bool notifyLog = true;
static volatile bool connected = false;
static volatile bool scanning = false;
static volatile bool busy = false;
static String lastAddress;

static String toHex(const uint8_t *data, size_t len) {
  String out;
  char b[4];
  for (size_t i = 0; i < len; i++) {
    snprintf(b, sizeof(b), "%02x", data[i]);
    out += b;
  }
  return out;
}

static bool hexToBytes(const String &hex, std::vector<uint8_t> &out) {
  String s = hex;
  s.replace(" ", "");
  s.replace(":", "");
  s.replace("-", "");
  if (s.length() % 2) return false;
  out.clear();
  for (size_t i = 0; i < s.length(); i += 2) {
    char *end = nullptr;
    long v = strtol(s.substring(i, i + 2).c_str(), &end, 16);
    if (!end || *end) return false;
    out.push_back((uint8_t)v);
  }
  return true;
}

static void logLine(const String &s) {
  Serial.println(s);
}

static void notifyCB(BLERemoteCharacteristic *c, uint8_t *data, size_t length, bool isNotify) {
  if (!notifyLog) return;
  Serial.printf("%s RX %s %s %s\n", TAG, c->getUUID().toString().c_str(),
                isNotify ? "notify" : "indicate", toHex(data, length).c_str());
}

static void scanCBResult(BLEAdvertisedDevice dev) {
  String name = dev.haveName() ? String(dev.getName().c_str()) : String("");
  String addr = String(dev.getAddress().toString().c_str());
  if (!name.length()) name = "(none)";
  for (auto &d : devices) {
    if (d.address == addr) {
      d.name = name;
      d.rssi = dev.getRSSI();
      d.addrType = (uint8_t)dev.getAddressType();
      return;
    }
  }
  DevInfo d;
  d.name = name;
  d.address = addr;
  d.rssi = dev.getRSSI();
  d.addrType = (uint8_t)dev.getAddressType();
  devices.push_back(d);
}

class ScanCB : public BLEAdvertisedDeviceCallbacks {
  void onResult(BLEAdvertisedDevice dev) override { scanCBResult(dev); }
};

static ScanCB scanCB;

class ClientCB : public BLEClientCallbacks {
  void onConnect(BLEClient *c) override {
    connected = true;
    logLine(String(TAG) + " EVENT CONNECTED " + String(c->getPeerAddress().toString().c_str()));
  }
  void onDisconnect(BLEClient *c) override {
    connected = false;
    logLine(String(TAG) + " EVENT DISCONNECTED");
  }
};

static ClientCB clientCB;

static void printDevices() {
  Serial.printf("%s DEVICES %u\n", TAG, (unsigned)devices.size());
  for (size_t i = 0; i < devices.size(); i++) {
    Serial.printf("%s  %u  %s  %s  %d dBm  type=%u\n", TAG, (unsigned)i,
                  devices[i].name.c_str(), devices[i].address.c_str(),
                  devices[i].rssi, devices[i].addrType);
  }
}

static BLERemoteCharacteristic *findChar(const String &uuid) {
  if (!client || !client->isConnected()) return nullptr;
  std::map<std::string, BLERemoteService *> *svcs = client->getServices();
  if (!svcs) return nullptr;
  for (auto &sv : *svcs) {
    std::map<std::string, BLERemoteCharacteristic *> *chars = sv.second->getCharacteristics();
    if (!chars) continue;
    for (auto &ch : *chars) {
      if (String(ch.second->getUUID().toString().c_str()).equalsIgnoreCase(uuid)) return ch.second;
    }
  }
  return nullptr;
}

static void subscribeAll() {
  if (!client || !client->isConnected()) return;
  std::map<std::string, BLERemoteService *> *svcs = client->getServices();
  if (!svcs) return;
  for (auto &sv : *svcs) {
    std::map<std::string, BLERemoteCharacteristic *> *chars = sv.second->getCharacteristics();
    if (!chars) continue;
    for (auto &ch : *chars) {
      BLERemoteCharacteristic *c = ch.second;
      if (c->canNotify() || c->canIndicate()) {
        bool useNotify = c->canNotify();
        c->registerForNotify(notifyCB, useNotify);
        Serial.printf("%s SUB %s %s\n", TAG, c->getUUID().toString().c_str(),
                      useNotify ? "notify" : "indicate");
      }
    }
  }
}

static void printGatt() {
  if (!client || !client->isConnected()) {
    logLine(String(TAG) + " NOT_CONNECTED");
    return;
  }
  std::map<std::string, BLERemoteService *> *svcs = client->getServices();
  if (!svcs) {
    logLine(String(TAG) + " NO_SERVICES");
    return;
  }
  Serial.printf("%s SERVICES %u\n", TAG, (unsigned)svcs->size());
  for (auto &sv : *svcs) {
    Serial.printf("%s SERVICE %s\n", TAG, sv.second->getUUID().toString().c_str());
    std::map<std::string, BLERemoteCharacteristic *> *chars = sv.second->getCharacteristics();
    if (!chars) continue;
    for (auto &ch : *chars) {
      BLERemoteCharacteristic *c = ch.second;
      Serial.printf("%s  CHAR %s%s%s%s%s\n", TAG,
                    c->getUUID().toString().c_str(),
                    c->canRead() ? " read" : "",
                    c->canWrite() ? " write" : "",
                    c->canNotify() ? " notify" : "",
                    c->canIndicate() ? " indicate" : "");
      std::map<std::string, BLERemoteDescriptor *> *descs = c->getDescriptors();
      if (descs) {
        for (auto &de : *descs) {
          Serial.printf("%s   DESC %s\n", TAG, de.second->getUUID().toString().c_str());
        }
      }
    }
  }
}

static bool connectAddress(const String &addr, uint8_t type) {
  if (client) {
    if (client->isConnected()) client->disconnect();
    delete client;
    client = nullptr;
  }
  client = BLEDevice::createClient();
  client->setClientCallbacks(&clientCB);
  client->setMTU(247);
  BLEAddress address(std::string(addr.c_str()));
  Serial.printf("%s CONNECT %s type=%u\n", TAG, addr.c_str(), type);
  bool ok = client->connect(address, (esp_ble_addr_type_t)type);
  if (!ok) {
    uint8_t other = (type == BLE_ADDR_TYPE_RANDOM) ? BLE_ADDR_TYPE_PUBLIC : BLE_ADDR_TYPE_RANDOM;
    Serial.printf("%s RETRY %s type=%u\n", TAG, addr.c_str(), other);
    ok = client->connect(address, (esp_ble_addr_type_t)other);
  }
  if (!ok) {
    Serial.printf("%s CONNECT_FAILED %s\n", TAG, addr.c_str());
    delete client;
    client = nullptr;
    connected = false;
    return false;
  }
  lastAddress = addr;
  connected = true;
  Serial.printf("%s CONNECTED %s mtu=%u\n", TAG, addr.c_str(), client->getMTU());
  delay(300);
  printGatt();
  subscribeAll();
  return true;
}

static bool connectIndex(int index) {
  if (index < 0 || index >= (int)devices.size()) {
    Serial.printf("%s BAD_INDEX\n", TAG);
    return false;
  }
  return connectAddress(devices[index].address, devices[index].addrType);
}

static void startScan(uint32_t seconds) {
  if (connected) {
    logLine(String(TAG) + " ALREADY_CONNECTED");
    return;
  }
  if (busy) return;
  busy = true;
  scanning = true;
  devices.clear();
  Serial.printf("%s SCAN_START %lus\n", TAG, (unsigned long)seconds);
  BLEScan *scan = BLEDevice::getScan();
  scan->setAdvertisedDeviceCallbacks(&scanCB, true);
  scan->setActiveScan(true);
  scan->setInterval(100);
  scan->setWindow(99);
  scan->start(seconds, false);
  scanning = false;
  printDevices();
  Serial.println(String(TAG) + " SCAN_DONE");
  if (autoConnect) {
    int found = -1;
    for (size_t i = 0; i < devices.size(); i++) {
      if (devices[i].name.equalsIgnoreCase(TARGET_NAME)) {
        found = (int)i;
        break;
      }
    }
    if (found >= 0) {
      Serial.printf("%s AUTO_TARGET %s\n", TAG, devices[found].address.c_str());
      connectIndex(found);
    }
  }
  busy = false;
}

static void disconnectClient() {
  if (client) {
    if (client->isConnected()) client->disconnect();
    delete client;
    client = nullptr;
  }
  connected = false;
  lastAddress = "";
  logLine(String(TAG) + " DISCONNECTED");
}

static void readChar(const String &uuid) {
  BLERemoteCharacteristic *c = findChar(uuid);
  if (!c) {
    Serial.printf("%s CHAR_NOT_FOUND %s\n", TAG, uuid.c_str());
    return;
  }
  if (!c->canRead()) {
    Serial.printf("%s CHAR_NOT_READABLE %s\n", TAG, uuid.c_str());
    return;
  }
  std::string v = c->readValue();
  Serial.printf("%s READ %s len=%u hex=%s\n", TAG, uuid.c_str(),
                (unsigned)v.size(), toHex((const uint8_t *)v.data(), v.size()).c_str());
}

static void writeChar(const String &uuid, const String &hex, bool response) {
  BLERemoteCharacteristic *c = findChar(uuid);
  if (!c) {
    Serial.printf("%s CHAR_NOT_FOUND %s\n", TAG, uuid.c_str());
    return;
  }
  std::vector<uint8_t> data;
  if (!hexToBytes(hex, data)) {
    Serial.printf("%s BAD_HEX\n", TAG);
    return;
  }
  c->writeValue(data.data(), data.size(), response);
  Serial.printf("%s WRITE %s len=%u\n", TAG, uuid.c_str(), (unsigned)data.size());
}

static void subChar(const String &uuid, bool on) {
  BLERemoteCharacteristic *c = findChar(uuid);
  if (!c) {
    Serial.printf("%s CHAR_NOT_FOUND %s\n", TAG, uuid.c_str());
    return;
  }
  if (!(c->canNotify() || c->canIndicate())) {
    Serial.printf("%s CHAR_NOT_NOTIFIABLE %s\n", TAG, uuid.c_str());
    return;
  }
  if (on) {
    bool useNotify = c->canNotify();
    c->registerForNotify(notifyCB, useNotify);
    Serial.printf("%s SUB %s %s\n", TAG, uuid.c_str(), useNotify ? "notify" : "indicate");
  } else {
    c->registerForNotify(nullptr, c->canNotify());
    Serial.printf("%s SUB %s OFF\n", TAG, uuid.c_str());
  }
}

static void readAll() {
  if (!client || !client->isConnected()) {
    logLine(String(TAG) + " NOT_CONNECTED");
    return;
  }
  std::map<std::string, BLERemoteService *> *svcs = client->getServices();
  if (!svcs) return;
  for (auto &sv : *svcs) {
    std::map<std::string, BLERemoteCharacteristic *> *chars = sv.second->getCharacteristics();
    if (!chars) continue;
    for (auto &ch : *chars) {
      BLERemoteCharacteristic *c = ch.second;
      if (!c->canRead()) continue;
      readChar(String(c->getUUID().toString().c_str()));
    }
  }
}

static void status() {
  Serial.printf("%s STATUS connected=%d auto=%d notifyLog=%d address=%s\n", TAG,
                connected ? 1 : 0, autoConnect ? 1 : 0, notifyLog ? 1 : 0,
                lastAddress.c_str());
}

static void help() {
  Serial.println(String(TAG) + " commands:");
  Serial.println("  scan              scan 5s");
  Serial.println("  list              list last scan");
  Serial.println("  auto 0|1          auto connect LINGYUE-BLE");
  Serial.println("  connect <idx|mac>");
  Serial.println("  disconnect");
  Serial.println("  services          dump GATT services/chars");
  Serial.println("  read <uuid>");
  Serial.println("  write <uuid> <hex>");
  Serial.println("  sub <uuid> 0|1");
  Serial.println("  notify 0|1        log notifications");
  Serial.println("  readall");
  Serial.println("  status");
}

static void handleCommand(String line) {
  line.trim();
  if (!line.length()) return;
  Serial.println(String(TAG) + " CMD " + line);
  if (line == "help") { help(); return; }
  if (line == "scan") { startScan(5); return; }
  if (line == "list") { printDevices(); return; }
  if (line == "disconnect") { disconnectClient(); return; }
  if (line == "services") { printGatt(); return; }
  if (line == "readall") { readAll(); return; }
  if (line == "status") { status(); return; }
  if (line.startsWith("auto ")) {
    autoConnect = line.substring(5).toInt() != 0;
    status();
    return;
  }
  if (line.startsWith("notify ")) {
    notifyLog = line.substring(7).toInt() != 0;
    status();
    return;
  }
  if (line.startsWith("connect ")) {
    String arg = line.substring(8);
    arg.trim();
    bool numeric = true;
    for (size_t i = 0; i < arg.length(); i++) if (!isDigit(arg[i])) numeric = false;
    if (numeric) connectIndex(arg.toInt());
    else connectAddress(arg, BLE_ADDR_TYPE_RANDOM);
    return;
  }
  if (line.startsWith("read ")) {
    readChar(line.substring(5));
    return;
  }
  if (line.startsWith("sub ")) {
    String rest = line.substring(4);
    int sp = rest.lastIndexOf(' ');
    if (sp < 0) {
      subChar(rest, true);
    } else {
      subChar(rest.substring(0, sp), rest.substring(sp + 1).toInt() != 0);
    }
    return;
  }
  if (line.startsWith("write ")) {
    String rest = line.substring(6);
    int sp = rest.indexOf(' ');
    if (sp < 0) {
      Serial.println(String(TAG) + " USAGE write <uuid> <hex>");
      return;
    }
    writeChar(rest.substring(0, sp), rest.substring(sp + 1), true);
    return;
  }
  help();
}

void setup() {
  Serial.begin(115200);
  delay(900);
  Serial.println();
  Serial.println(String(TAG) + " BLE bridge starting");
  BLEDevice::init("");
  help();
  startScan(3);
}

void loop() {
  while (Serial.available()) {
    String line = Serial.readStringUntil('\n');
    handleCommand(line);
  }
  if (autoConnect && !connected && !busy && !scanning) {
    delay(1000);
    startScan(3);
  }
  delay(30);
}
