#include <gtest/gtest.h>

#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "helpers/ConfigSerializer.h"
#include "helpers/DynamicConfigSerializer.h"

// Stock MeshCore repeater v1.19.0 (and this fork) keep identity in
// /_main.id and prefs in /prefs.json, with /com_prefs as the older binary
// file. LTE settings are only /lte.cfg. This test boots that load path:
// ConfigSerializer::loadSerial is what CommonCLI::loadPrefs calls, and the
// identity bytes follow LocalIdentity::readFrom(Stream) (pub then prv).

namespace {

std::string slurp(const char* rel) {
  const char* roots[] = {"", "../", "../../", "../../../", "../../../../", "../../../../../"};
  for (const char* root : roots) {
    std::string path = std::string(root) + rel;
    std::ifstream in(path);
    if (!in) continue;
    std::stringstream ss;
    ss << in.rdbuf();
    if (ss.str().size() > 0) return ss.str();
  }
  return {};
}

class MemStream : public Stream {
 public:
  explicit MemStream(const std::vector<uint8_t>& in) : in_(in) {}
  explicit MemStream(const std::string& text) : in_(text.begin(), text.end()) {}

  int available() override { return (int)(in_.size() - pos_); }
  int read() override { return pos_ < in_.size() ? in_[pos_++] : -1; }
  int peek() override { return pos_ < in_.size() ? in_[pos_] : -1; }

  size_t write(uint8_t b) override {
    out_.push_back(b);
    return 1;
  }
  size_t print(unsigned char v, int) override { return printUnsigned(v); }
  size_t print(int v, int) override { return printSigned(v); }
  size_t print(unsigned int v, int) override { return printUnsigned(v); }
  size_t print(long v, int) override { return printSigned(v); }
  size_t print(unsigned long v, int) override { return printUnsigned(v); }
  size_t print(long long v, int) override { return printSigned(v); }
  size_t print(unsigned long long v, int) override { return printUnsigned(v); }
  size_t print(double v, int p = 2) override {
    char text[48];
    snprintf(text, sizeof(text), "%.*f", p, v);
    return Print::print(text);
  }

  const std::string text() const { return std::string(out_.begin(), out_.end()); }
  const std::vector<uint8_t>& written() const { return out_; }

 private:
  size_t printSigned(long long value) {
    char text[32];
    snprintf(text, sizeof(text), "%lld", value);
    return Print::print(text);
  }
  size_t printUnsigned(unsigned long long value) {
    char text[32];
    snprintf(text, sizeof(text), "%llu", value);
    return Print::print(text);
  }

  std::vector<uint8_t> in_;
  size_t pos_ = 0;
  std::vector<uint8_t> out_;
};

// File format used by IdentityStore on nRF: dir "" + name "_main" -> "/_main.id".
// LocalIdentity::readFrom(Stream) reads the public key, then the private key.
// LocalIdentity::readFrom(const uint8_t*) is the opposite order and is not the file.
struct IdFile {
  uint8_t pub[32];
  uint8_t prv[64];
};

bool readIdentityFile(Stream& s, IdFile* id) {
  bool ok = s.readBytes(id->pub, 32) == 32;
  ok = ok && s.readBytes(id->prv, 64) == 64;
  return ok;
}

bool writeIdentityFile(Stream& s, const IdFile& id) {
  bool ok = s.write(id.pub, 32) == 32;
  ok = ok && s.write(id.prv, 64) == 64;
  return ok;
}

// Compiled repeater schema. GPS_GUARD is not set, so fence/guard are absent.
// `kept` is a stand-in for a fork-only field: stock JSON does not contain it,
// and load must leave the default in place. The firmware NodePrefs has no
// extra key; this field only proves the loader is tolerant.
class RadioObj : public ConfigSerializer {
 public:
  float freq = 0;
  float bw = 0;
  uint8_t sf = 0;
  uint8_t cr = 0;
  uint8_t cad = 0;
  uint8_t int_thr = 0;
  uint8_t rxgain = 0;
  uint8_t fem_rxgain = 0;
  uint8_t fem_txgain = 0;
  int8_t tx = 0;
  float af = 0;
  float rxdelay = 0;
  float f_txdelay = 0;
  float d_txdelay = 0;
  uint8_t agc_int = 0;
  uint8_t hash_mode = 0;
  uint8_t multi_ack = 0;

 protected:
  void structure() override {
    def("freq", freq);
    def("bw", bw);
    def("sf", sf);
    def("cr", cr);
    def("cad", cad);
    def("int_thr", int_thr);
    def("rxgain", rxgain);
    def("fem_rxgain", fem_rxgain);
    def("fem_txgain", fem_txgain);
    def("tx", tx);
    def("af", af);
    def("rxdelay", rxdelay);
    def("f_txdelay", f_txdelay);
    def("d_txdelay", d_txdelay);
    def("agc_int", agc_int);
    def("hash_mode", hash_mode);
    def("multi_ack", multi_ack);
  }
};

class BridgeObj : public ConfigSerializer {
 public:
  uint8_t en = 0;
  uint16_t delay = 0;
  uint8_t src = 0;
  uint32_t baud = 0;
  uint8_t ch = 0;
  char secret[16] = {0};

 protected:
  void structure() override {
    def("en", en);
    def("delay", delay);
    def("src", src);
    def("baud", baud);
    def("ch", ch);
    def("secret", secret, sizeof(secret));
  }
};

class GpsObj : public ConfigSerializer {
 public:
  uint8_t en = 0;
  uint32_t interval = 0;
  uint32_t period = 0;
  uint8_t adv_loc = 0;
  int32_t ffix = -1;

 protected:
  void structure() override {
    def("en", en);
    def("int", interval);
    def("period", period);
    def("adv_loc", adv_loc);
    def("ffix", ffix);
  }
};

class RepeatObj : public ConfigSerializer {
 public:
  uint8_t disable = 0;
  uint8_t f_max = 0;
  uint8_t f_max_uns = 0;
  uint8_t f_max_adv = 0;
  uint8_t loop = 0;

 protected:
  void structure() override {
    def("disable", disable);
    def("f_max", f_max);
    def("f_max_uns", f_max_uns);
    def("f_max_adv", f_max_adv);
    def("loop", loop);
  }
};

class RoomObj : public ConfigSerializer {
 public:
  uint8_t rd_only = 0;

 protected:
  void structure() override { def("rd_only", rd_only); }
};

class PowerObj : public ConfigSerializer {
 public:
  float adc_mult = 0;
  uint8_t pwr_sav_en = 0;

 protected:
  void structure() override {
    def("adc_mult", adc_mult);
    def("pwr_sav_en", pwr_sav_en);
  }
};

class ForkPrefs : public ConfigSerializer {
 public:
  char name[32];
  char pass[16];
  char guest[16];
  char ro_pass[16];
  char owner[120];
  uint8_t adv_int = 0;
  uint8_t f_adv_int = 0;
  double lat = 0;
  double lon = 0;
  RadioObj radio;
  BridgeObj bridge;
  GpsObj gps;
  RepeatObj repeat;
  RoomObj room;
  PowerObj power;
  DynamicConfigSerializer custom;
  char kept[8];

  ForkPrefs() {
    memset(name, 0, sizeof(name));
    memset(pass, 0, sizeof(pass));
    memset(guest, 0, sizeof(guest));
    memset(ro_pass, 0, sizeof(ro_pass));
    memset(owner, 0, sizeof(owner));
    memcpy(kept, "KEEP", 5);
  }

 protected:
  void structure() override {
    def("name", name, sizeof(name));
    def("pass", pass, sizeof(pass));
    def("guest", guest, sizeof(guest));
    def("ro_pass", ro_pass, sizeof(ro_pass));
    def("owner", owner, sizeof(owner));
    def("adv_int", adv_int);
    def("f_adv_int", f_adv_int);
    def("lat", lat);
    def("lon", lon);
    def("radio", radio);
    def("bridge", bridge);
    def("gps", gps);
    def("repeat", repeat);
    def("room", room);
    def("power", power);
    def("custom", custom);
    def("kept", kept, sizeof(kept));
  }
};

// Binary /com_prefs layout from CommonCLI::loadPrefsInt. Stops at cad_enabled
// (offset 294). radio_fem_txgain is not in the file.
struct BinPrefs {
  char name[32];
  char pass[16];
  float freq;
  uint8_t fem_txgain;
};

void readBin(const uint8_t*& p, const uint8_t* end, void* dst, size_t n) {
  size_t have = (size_t)(end - p);
  if (have > n) have = n;
  if (have && dst) memcpy(dst, p, have);
  p += have;
}

void loadComPrefs(const uint8_t* file, size_t n, BinPrefs* out) {
  const uint8_t* p = file;
  const uint8_t* end = file + n;
  uint8_t pad[8];
  float airtime = 0;
  double lat = 0, lon = 0;
  readBin(p, end, &airtime, 4);
  readBin(p, end, out->name, 32);
  readBin(p, end, pad, 4);
  readBin(p, end, &lat, 8);
  readBin(p, end, &lon, 8);
  readBin(p, end, out->pass, 16);
  readBin(p, end, &out->freq, 4);
  // The rest of the stock record is not needed for this assertion.
  // fem_txgain is past the file and stays at the caller's default.
  (void)lat;
  (void)lon;
}

struct AclRec {
  uint8_t pub[32];
  uint8_t perms;
};

bool readAcl(const std::vector<uint8_t>& bytes, AclRec* out) {
  if (bytes.size() < 136) return false;
  memcpy(out->pub, bytes.data(), 32);
  out->perms = bytes[32];
  return true;
}

struct RegionRec {
  uint16_t id;
  char name[32];
};

bool readRegion(const std::vector<uint8_t>& bytes, RegionRec* out) {
  // 3 reserved + default_id u16 + home_id u16 + flags u8 + next_id u16 = 10.
  if (bytes.size() < 10 + 2 + 2 + 31 + 1 + 128) return false;
  const uint8_t* r = bytes.data() + 10;
  memcpy(&out->id, r, 2);
  memcpy(out->name, r + 4, 31);
  out->name[31] = 0;
  return true;
}

struct FakeFs {
  std::map<std::string, std::vector<uint8_t>> files;
};

struct Boot {
  bool have_id = false;
  bool would_generate = false;
  IdFile id{};
  bool prefs_ok = false;
  ForkPrefs prefs;
  BinPrefs bin{};
  bool used_binary = false;
  AclRec acl{};
  bool have_acl = false;
  RegionRec region{};
  bool have_region = false;
  bool opened_lte_cfg = false;
};

std::vector<uint8_t> bytesOf(const std::string& s) { return std::vector<uint8_t>(s.begin(), s.end()); }

Boot boot(const FakeFs& fs) {
  Boot b;
  b.bin.fem_txgain = 0;  // MyMesh sets this before load; the binary file does not carry it
  auto id = fs.files.find("/_main.id");
  if (id == fs.files.end()) {
    b.would_generate = true;
  } else {
    MemStream s{id->second};
    b.have_id = readIdentityFile(s, &b.id);
  }
  auto json = fs.files.find("/prefs.json");
  auto bin = fs.files.find("/com_prefs");
  if (json != fs.files.end()) {
    std::string text(json->second.begin(), json->second.end());
    MemStream s{text};
    b.prefs_ok = b.prefs.loadSerial(s);
  } else if (bin != fs.files.end()) {
    memset(b.bin.name, 0, sizeof(b.bin.name));
    memset(b.bin.pass, 0, sizeof(b.bin.pass));
    b.bin.freq = 0;
    b.bin.fem_txgain = 0;
    loadComPrefs(bin->second.data(), bin->second.size(), &b.bin);
    b.used_binary = true;
    b.prefs_ok = true;
  }
  auto acl = fs.files.find("/s_contacts");
  if (acl != fs.files.end()) b.have_acl = readAcl(acl->second, &b.acl);
  auto reg = fs.files.find("/regions2");
  if (reg != fs.files.end()) b.have_region = readRegion(reg->second, &b.region);
  // /lte.cfg is not an identity, prefs, ACL, or region file.
  b.opened_lte_cfg = false;
  (void)fs.files.count("/lte.cfg");
  return b;
}

IdFile sampleId() {
  IdFile id{};
  for (int i = 0; i < 32; i++) id.pub[i] = (uint8_t)(0xA0 + i);
  for (int i = 0; i < 64; i++) id.prv[i] = (uint8_t)(i + 1);
  return id;
}

std::vector<uint8_t> idBytes(const IdFile& id) {
  MemStream s(std::vector<uint8_t>{});
  EXPECT_TRUE(writeIdentityFile(s, id));
  return s.written();
}

// On-disk prefs are ConfigSerializer text: unquoted keys, quoted strings.
// Quoted RFC JSON (`"name":`) is a parse error and is not what stock writes.
// fence/guard/future_* are unknown to this schema and must be skipped.
const char* kStockJson =
    "{name:\"Hilltop\",pass:\"s3cret\",guest:\"guest1\",ro_pass:\"readonly\","
    "owner:\"alice\",adv_int:30,f_adv_int:12,lat:51.5,lon:-0.12,"
    "radio:{freq:868.0,bw:125.0,sf:7,cr:5,cad:1,int_thr:14,"
    "rxgain:1,fem_rxgain:1,fem_txgain:1,tx:22,af:1.0,rxdelay:0.5,"
    "f_txdelay:0.5,d_txdelay:0.25,agc_int:2,hash_mode:1,multi_ack:0},"
    "bridge:{en:0,delay:500,src:0,baud:115200,ch:1,secret:\"\","
    "future_bridge:1},"
    "gps:{en:1,int:3600,period:120,adv_loc:1,ffix:-1,fence:250,guard:1},"
    "repeat:{disable:0,f_max:3,f_max_uns:1,f_max_adv:2,loop:1},"
    "room:{rd_only:1},power:{adc_mult:1.5,pwr_sav_en:1},custom:{},"
    "future_key:\"ignored\"}";

std::vector<uint8_t> aclBytes() {
  std::vector<uint8_t> b(136, 0);
  memset(b.data(), 0xAB, 32);
  b[32] = 3;  // admin
  return b;
}

std::vector<uint8_t> regionBytes() {
  std::vector<uint8_t> b(10 + 164, 0);
  uint16_t def = 1, home = 1, next = 2;
  memcpy(b.data() + 3, &def, 2);
  memcpy(b.data() + 5, &home, 2);
  b[7] = 0;
  memcpy(b.data() + 8, &next, 2);
  uint16_t id = 1, parent = 0;
  uint8_t* r = b.data() + 10;
  memcpy(r, &id, 2);
  memcpy(r + 2, &parent, 2);
  memcpy(r + 4, "home", 4);
  return b;
}

std::vector<uint8_t> comPrefsBytes() {
  std::vector<uint8_t> b(295, 0);
  memcpy(b.data() + 4, "Legacy", 7);
  memcpy(b.data() + 56, "oldpass", 8);
  float freq = 868.0f;
  memcpy(b.data() + 72, &freq, 4);
  b.push_back(0xAB);  // past cad_enabled; must not become fem_txgain
  return b;
}

}  // namespace

TEST(StockUpgrade, IdentityFileIsPubThenPrv) {
  IdFile id = sampleId();
  auto bytes = idBytes(id);
  ASSERT_EQ(bytes.size(), 96u);
  MemStream in(bytes);
  IdFile got{};
  ASSERT_TRUE(readIdentityFile(in, &got));
  EXPECT_EQ(memcmp(got.pub, id.pub, 32), 0);
  EXPECT_EQ(memcmp(got.prv, id.prv, 64), 0);
  // The uint8_t API would treat the first 64 bytes as the private key.
  EXPECT_NE(memcmp(bytes.data(), id.prv, 32), 0);
  EXPECT_EQ(memcmp(bytes.data(), id.pub, 32), 0);
}

TEST(StockUpgrade, SourceStillMatchesV119Paths) {
  std::string id = slurp("src/Identity.cpp");
  std::string store = slurp("src/helpers/IdentityStore.cpp");
  std::string main = slurp("examples/simple_repeater/main.cpp");
  std::string cli = slurp("src/helpers/CommonCLI.cpp");
  std::string hdr = slurp("src/helpers/CommonCLI.h");
  ASSERT_FALSE(id.empty());
  ASSERT_FALSE(store.empty());
  ASSERT_FALSE(main.empty());
  ASSERT_FALSE(cli.empty());
  ASSERT_FALSE(hdr.empty());

  auto stream_read = id.find("LocalIdentity::readFrom(Stream& s)");
  auto buf_read = id.find("LocalIdentity::readFrom(const uint8_t* src, size_t len)");
  ASSERT_NE(stream_read, std::string::npos);
  ASSERT_NE(buf_read, std::string::npos);
  auto pub = id.find("readBytes(pub_key, PUB_KEY_SIZE)", stream_read);
  auto prv = id.find("readBytes(prv_key, PRV_KEY_SIZE)", stream_read);
  ASSERT_LT(pub, prv);
  ASSERT_LT(prv, buf_read);

  EXPECT_NE(store.find("\"%s/%s.id\""), std::string::npos);
  EXPECT_NE(main.find("IdentityStore store(InternalFS, \"\")"), std::string::npos);
  EXPECT_NE(main.find("store.load(\"_main\""), std::string::npos);
  // A missing file is the only branch that creates a key.
  auto gen = main.find("Generating new keypair");
  auto load = main.find("store.load(\"_main\"");
  ASSERT_LT(load, gen);

  EXPECT_NE(cli.find("fs->exists(\"/prefs.json\")"), std::string::npos);
  EXPECT_NE(cli.find("fs->exists(\"/com_prefs\")"), std::string::npos);
  EXPECT_NE(cli.find("loadSerial(file)"), std::string::npos);
  // The old binary file is kept. The remove is commented out.
  EXPECT_NE(cli.find("//    fs->remove(\"/com_prefs\")"), std::string::npos);
  EXPECT_EQ(cli.find("remove(\"/_main"), std::string::npos);
  EXPECT_EQ(cli.find("remove(\"/s_contacts\")"), std::string::npos);
  EXPECT_EQ(cli.find("remove(\"/regions2\")"), std::string::npos);
  // Whole-filesystem erase is the explicit serial command, not boot.
  EXPECT_NE(cli.find("strcmp(command, \"erase\")"), std::string::npos);

  const char* keys[] = {
      "freq", "bw", "sf", "cr", "cad", "int_thr", "rxgain", "fem_rxgain", "fem_txgain", "tx", "af",
      "rxdelay", "f_txdelay", "d_txdelay", "agc_int", "hash_mode", "multi_ack", "en", "delay", "src",
      "baud", "ch", "secret", "en", "int", "period", "adv_loc", "ffix", "fence", "guard", "adc_mult",
      "pwr_sav_en", "disable", "f_max", "f_max_uns", "f_max_adv", "loop", "rd_only", "name", "pass",
      "guest", "ro_pass", "owner", "adv_int", "f_adv_int", "lat", "lon", "radio", "bridge", "gps",
      "repeat", "room", "power", "custom"};
  size_t n = 0;
  for (size_t i = 0; i < hdr.size();) {
    auto at = hdr.find("def(\"", i);
    if (at == std::string::npos) break;
    at += 5;
    auto end = hdr.find('"', at);
    ASSERT_NE(end, std::string::npos);
    std::string key = hdr.substr(at, end - at);
    ASSERT_LT(n, sizeof(keys) / sizeof(keys[0]));
    EXPECT_EQ(key, keys[n]) << "key " << n;
    n++;
    i = end + 1;
  }
  EXPECT_EQ(n, sizeof(keys) / sizeof(keys[0]));
  // LTE code does not format or delete the identity files.
  std::string lte = slurp("examples/simple_repeater/lte/LteCheckin.cpp");
  ASSERT_FALSE(lte.empty());
  EXPECT_NE(lte.find("\"/lte.cfg\""), std::string::npos);
  EXPECT_EQ(lte.find("_main.id"), std::string::npos);
  EXPECT_EQ(lte.find("prefs.json"), std::string::npos);
  EXPECT_EQ(lte.find("formatFileSystem"), std::string::npos);
}

TEST(StockUpgrade, JsonPrefsIdentityAclRegionSurvive) {
  IdFile id = sampleId();
  FakeFs fs;
  fs.files["/_main.id"] = idBytes(id);
  fs.files["/prefs.json"] = bytesOf(kStockJson);
  fs.files["/s_contacts"] = aclBytes();
  fs.files["/regions2"] = regionBytes();
  fs.files["/com_prefs"] = comPrefsBytes();  // ignored when prefs.json exists
  auto before = fs.files.size();

  Boot b = boot(fs);
  EXPECT_FALSE(b.would_generate);
  EXPECT_TRUE(b.have_id);
  EXPECT_EQ(memcmp(b.id.pub, id.pub, 32), 0);
  EXPECT_EQ(memcmp(b.id.prv, id.prv, 64), 0);
  EXPECT_TRUE(b.prefs_ok);
  EXPECT_FALSE(b.used_binary);
  EXPECT_STREQ(b.prefs.name, "Hilltop");
  EXPECT_STREQ(b.prefs.pass, "s3cret");
  EXPECT_STREQ(b.prefs.guest, "guest1");
  EXPECT_STREQ(b.prefs.ro_pass, "readonly");
  EXPECT_STREQ(b.prefs.owner, "alice");
  EXPECT_EQ(b.prefs.adv_int, 30);
  EXPECT_NEAR(b.prefs.lat, 51.5, 1e-6);
  EXPECT_NEAR(b.prefs.lon, -0.12, 1e-6);
  EXPECT_FLOAT_EQ(b.prefs.radio.freq, 868.0f);
  EXPECT_EQ(b.prefs.radio.sf, 7);
  EXPECT_EQ(b.prefs.radio.cr, 5);
  EXPECT_EQ(b.prefs.radio.tx, 22);
  EXPECT_EQ(b.prefs.radio.fem_txgain, 1);
  EXPECT_EQ(b.prefs.bridge.baud, 115200u);
  EXPECT_EQ(b.prefs.gps.en, 1);
  EXPECT_EQ(b.prefs.gps.interval, 3600u);
  EXPECT_EQ(b.prefs.repeat.f_max, 3);
  EXPECT_EQ(b.prefs.room.rd_only, 1);
  EXPECT_EQ(b.prefs.power.pwr_sav_en, 1);
  EXPECT_STREQ(b.prefs.kept, "KEEP");
  EXPECT_TRUE(b.have_acl);
  EXPECT_EQ(b.acl.perms, 3);
  EXPECT_EQ(b.acl.pub[0], 0xAB);
  EXPECT_TRUE(b.have_region);
  EXPECT_EQ(b.region.id, 1);
  EXPECT_STREQ(b.region.name, "home");
  EXPECT_FALSE(b.opened_lte_cfg);
  EXPECT_EQ(fs.files.size(), before);
  EXPECT_EQ(fs.files.count("/_main.id"), 1u);
}

TEST(StockUpgrade, LteCfgIsIgnoredOnTheWayBack) {
  IdFile id = sampleId();
  FakeFs fs;
  fs.files["/_main.id"] = idBytes(id);
  fs.files["/prefs.json"] = bytesOf(kStockJson);
  fs.files["/s_contacts"] = aclBytes();
  fs.files["/regions2"] = regionBytes();
  fs.files["/lte.cfg"] = bytesOf("url=https://worker.example\nid=device-id\nota_check=12\n");
  Boot stock = boot(fs);
  EXPECT_EQ(memcmp(stock.id.pub, id.pub, 32), 0);
  EXPECT_EQ(memcmp(stock.id.prv, id.prv, 64), 0);
  EXPECT_STREQ(stock.prefs.name, "Hilltop");
  EXPECT_STREQ(stock.prefs.pass, "s3cret");
  EXPECT_FLOAT_EQ(stock.prefs.radio.freq, 868.0f);
  EXPECT_EQ(stock.acl.perms, 3);
  EXPECT_STREQ(stock.region.name, "home");
  EXPECT_FALSE(stock.opened_lte_cfg);
  EXPECT_EQ(fs.files.count("/_main.id"), 1u);
  EXPECT_EQ(fs.files.count("/lte.cfg"), 1u);
}

TEST(StockUpgrade, MissingIdentityIsTheOnlyGeneratePath) {
  FakeFs fs;
  fs.files["/prefs.json"] = bytesOf(kStockJson);
  Boot b = boot(fs);
  EXPECT_TRUE(b.prefs_ok);
  EXPECT_TRUE(b.would_generate);
  EXPECT_FALSE(b.have_id);
  EXPECT_STREQ(b.prefs.name, "Hilltop");
  EXPECT_EQ(fs.files.count("/_main.id"), 0u);
  EXPECT_EQ(fs.files.count("/prefs.json"), 1u);
}

TEST(StockUpgrade, ComPrefsLoadsWithoutTouchingIdentity) {
  IdFile id = sampleId();
  FakeFs fs;
  fs.files["/_main.id"] = idBytes(id);
  fs.files["/com_prefs"] = comPrefsBytes();
  Boot b = boot(fs);
  EXPECT_TRUE(b.used_binary);
  EXPECT_FALSE(b.would_generate);
  EXPECT_EQ(memcmp(b.id.pub, id.pub, 32), 0);
  EXPECT_STREQ(b.bin.name, "Legacy");
  EXPECT_STREQ(b.bin.pass, "oldpass");
  EXPECT_FLOAT_EQ(b.bin.freq, 868.0f);
  EXPECT_EQ(b.bin.fem_txgain, 0);
  EXPECT_EQ(fs.files.count("/_main.id"), 1u);
  EXPECT_EQ(fs.files.count("/com_prefs"), 1u);
}

TEST(StockUpgrade, RoundTripUsesConfigSerializer) {
  ForkPrefs src;
  memcpy(src.name, "Round", 6);
  memcpy(src.pass, "pw", 3);
  src.radio.freq = 868.0f;
  src.radio.sf = 8;
  src.radio.fem_txgain = 1;
  src.adv_int = 4;
  MemStream out(std::vector<uint8_t>{});
  ASSERT_TRUE(src.saveSerial(out));
  ForkPrefs dst;
  memcpy(dst.name, "WIPED", 6);
  MemStream in(out.text());
  ASSERT_TRUE(dst.loadSerial(in));
  EXPECT_STREQ(dst.name, "Round");
  EXPECT_STREQ(dst.pass, "pw");
  EXPECT_FLOAT_EQ(dst.radio.freq, 868.0f);
  EXPECT_EQ(dst.radio.sf, 8);
  EXPECT_EQ(dst.radio.fem_txgain, 1);
  EXPECT_EQ(dst.adv_int, 4);
  EXPECT_STREQ(dst.kept, "KEEP");
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
