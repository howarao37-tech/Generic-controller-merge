#include <jni.h>
#include <android/log.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <poll.h>
#include <cerrno>
#include <cstring>
#include <cmath>
#include <cctype>
#include <algorithm>
#include <string>
#include <sstream>
#include <vector>
#include <map>
#include <mutex>
#include <thread>
#include <atomic>

#define LOG_TAG "joyncon_native"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace {
constexpr int VENDOR_NINTENDO = 0x057e, PRODUCT_JOYCON_L = 0x2006, PRODUCT_JOYCON_R = 0x2007;
constexpr int VIRTUAL_VENDOR = 0x0ee2, VIRTUAL_PRODUCT = 0x0001, ROLE_LEFT = 0, ROLE_RIGHT = 1;

std::string to_lower(const std::string &s) {
    std::string out = s;
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return std::tolower(c); });
    return out;
}
bool ends_with(const std::string &s, const std::string &suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}
std::string json_escape(const std::string &in) {
    std::string out; out.reserve(in.size());
    for (char c : in) {
        if (c == '"' || c == '\\') out += '\\';
        if ((unsigned char) c >= 0x20) out += c;
    }
    return out;
}

struct AbsInfoCache { int minVal = 0, maxVal = 0; bool known = false; };
struct DeviceCtx {
    std::atomic<int> fd{-1}; std::atomic<bool> grabbed{false}, running{false};
    std::string name, path, rawCodesJson = "[]";
    std::map<int, AbsInfoCache> absInfo; std::thread th;
};
struct StickCal { int deadzonePercent = 12; bool invertX = false, invertY = false; };
struct MapEntry { int role, rawType, rawCode; std::string output; };
enum class OutKind { KEY, DPAD_UP, DPAD_DOWN, DPAD_LEFT, DPAD_RIGHT, STICK_LX, STICK_LY, STICK_RX, STICK_RY, TRIGGER_L_AXIS, TRIGGER_R_AXIS };
struct OutputSpec { OutKind kind; int keyCode = 0; };

DeviceCtx g_left, g_right;
std::mutex g_state_mutex, g_mapping_mutex;
int g_uinput_fd = -1;
std::atomic<bool> g_uinput_active{false}, g_dpad_up{false}, g_dpad_down{false}, g_dpad_left{false}, g_dpad_right{false}, g_supervisor_running{false};
std::string g_last_error;
std::vector<MapEntry> g_mapping;
StickCal g_leftCal, g_rightCal;
std::thread g_supervisor_thread;

const std::map<std::string, OutputSpec> &output_table() {
    static const std::map<std::string, OutputSpec> table = {
        {"BUTTON_A", {OutKind::KEY, BTN_SOUTH}}, {"BUTTON_B", {OutKind::KEY, BTN_EAST}},
        {"BUTTON_X", {OutKind::KEY, BTN_NORTH}}, {"BUTTON_Y", {OutKind::KEY, BTN_WEST}},
        {"BUMPER_L", {OutKind::KEY, BTN_TL}}, {"BUMPER_R", {OutKind::KEY, BTN_TR}},
        {"TRIGGER_ZL", {OutKind::KEY, BTN_TL2}}, {"TRIGGER_ZR", {OutKind::KEY, BTN_TR2}},
        {"TRIGGER_ZL_AXIS", {OutKind::TRIGGER_L_AXIS, 0}}, {"TRIGGER_ZR_AXIS", {OutKind::TRIGGER_R_AXIS, 0}},
        {"BUTTON_MINUS", {OutKind::KEY, BTN_SELECT}}, {"BUTTON_PLUS", {OutKind::KEY, BTN_START}},
        {"BUTTON_HOME", {OutKind::KEY, BTN_MODE}}, {"BUTTON_CAPTURE", {OutKind::KEY, BTN_Z}},
        {"STICK_L_CLICK", {OutKind::KEY, BTN_THUMBL}}, {"STICK_R_CLICK", {OutKind::KEY, BTN_THUMBR}},
        {"RAIL_SL_LEFT", {OutKind::KEY, BTN_TRIGGER_HAPPY1}}, {"RAIL_SR_LEFT", {OutKind::KEY, BTN_TRIGGER_HAPPY2}},
        {"RAIL_SL_RIGHT", {OutKind::KEY, BTN_TRIGGER_HAPPY3}}, {"RAIL_SR_RIGHT", {OutKind::KEY, BTN_TRIGGER_HAPPY4}},
        {"DPAD_UP", {OutKind::DPAD_UP, 0}}, {"DPAD_DOWN", {OutKind::DPAD_DOWN, 0}},
        {"DPAD_LEFT", {OutKind::DPAD_LEFT, 0}}, {"DPAD_RIGHT", {OutKind::DPAD_RIGHT, 0}},
        {"LEFT_STICK_X", {OutKind::STICK_LX, 0}}, {"LEFT_STICK_Y", {OutKind::STICK_LY, 0}},
        {"RIGHT_STICK_X", {OutKind::STICK_RX, 0}}, {"RIGHT_STICK_Y", {OutKind::STICK_RY, 0}},
    };
    return table;
}

bool output_spec_for(const std::string &name, OutputSpec &out) {
    auto &t = output_table(); auto it = t.find(name);
    if (it == t.end()) return false; out = it->second; return true;
}
std::string key_name(int c) { return "KEY_" + std::to_string(c); }
std::string abs_name(int c) { return "ABS_" + std::to_string(c); }

std::string extract_str(const std::string &s, const std::string &k) {
    auto p = s.find("\"" + k + "\":\""); if (p == std::string::npos) return "";
    p += k.size() + 4; auto e = s.find('"', p);
    return (e == std::string::npos) ? "" : s.substr(p, e - p);
}
long extract_int(const std::string &s, const std::string &k) {
    auto p = s.find("\"" + k + "\":"); if (p == std::string::npos) return 0;
    p += k.size() + 3; size_t e = p;
    while (e < s.size() && (isdigit((unsigned char) s[e]) || s[e] == '-')) e++;
    return (e == p) ? 0 : strtol(s.substr(p, e - p).c_str(), nullptr, 10);
}
bool extract_bool(const std::string &s, const std::string &k) {
    auto p = s.find("\"" + k + "\":"); return p != std::string::npos && s.compare(p + k.size() + 3, 4, "true") == 0;
}

void parse_mapping(const std::string &json) {
    std::vector<MapEntry> nm;
    auto ep = json.find("\"entries\":[");
    if (ep != std::string::npos) {
        size_t i = ep + 11, os = std::string::npos; int d = 0;
        while (i < json.size()) {
            char c = json[i];
            if (c == '{') { if (d == 0) os = i; d++; }
            else if (c == '}') {
                d--;
                if (d == 0 && os != std::string::npos) {
                    std::string obj = json.substr(os, i - os + 1);
                    nm.push_back({(extract_str(obj, "role") == "RIGHT") ? ROLE_RIGHT : ROLE_LEFT,
                        (extract_str(obj, "rawType") == "ABS") ? 1 : 0, (int) extract_int(obj, "rawCode"), extract_str(obj, "output")});
                    os = std::string::npos;
                }
            } else if (c == ']' && d == 0) break;
            i++;
        }
    }
    auto pcal = [&](const std::string &k) {
        StickCal cal; auto p = json.find("\"" + k + "\":{");
        if (p != std::string::npos) {
            auto e = json.find('}', p);
            if (e != std::string::npos) {
                std::string ch = json.substr(p, e - p + 1);
                cal.deadzonePercent = (int) extract_int(ch, "deadzone");
                cal.invertX = extract_bool(ch, "invertX"); cal.invertY = extract_bool(ch, "invertY");
            }
        }
        return cal;
    };
    StickCal lc = pcal("leftCal"), rc = pcal("rightCal");
    std::lock_guard<std::mutex> lock(g_mapping_mutex);
    g_mapping = std::move(nm); g_leftCal = lc; g_rightCal = rc;
}

std::string enumerate_codes_json(int fd) {
    std::ostringstream out; out << "["; bool first = true;
    std::vector<unsigned char> kb(96, 0), ab(8, 0);
    if (ioctl(fd, EVIOCGBIT(EV_KEY, kb.size()), kb.data()) >= 0) {
        for (int c = 0; c < 768; c++) if ((kb.at(c / 8) >> (c % 8)) & 1) {
            if (!first) out << ","; first = false;
            out << "{\"type\":\"KEY\",\"code\":" << c << ",\"name\":\"" << json_escape(key_name(c)) << "\"}";
        }
    }
    if (ioctl(fd, EVIOCGBIT(EV_ABS, ab.size()), ab.data()) >= 0) {
        for (int c = 0; c < 64; c++) if ((ab.at(c / 8) >> (c % 8)) & 1) {
            if (!first) out << ","; first = false;
            out << "{\"type\":\"ABS\",\"code\":" << c << ",\"name\":\"" << json_escape(abs_name(c)) << "\"}";
        }
    }
    out << "]"; return out.str();
}

bool has_gamepad_key(const std::vector<unsigned char> &kb) {
    auto test = [&](int c) { size_t idx = (size_t)(c / 8); return idx < kb.size() && ((kb.at(idx) >> (c % 8)) & 1) != 0; };
    for (int c = BTN_JOYSTICK; c <= BTN_THUMBR; c++) if (test(c)) return true;
    for (int c = BTN_DPAD_UP; c <= BTN_DPAD_RIGHT; c++) if (test(c)) return true;
    return false;
}

int infer_role_from_name(const std::string &name) {
    std::string l = to_lower(name);
    if (l == "atom r" || ends_with(l, " r") || l.find("(r)") != std::string::npos || l.find("right") != std::string::npos || l.find("_r") != std::string::npos || l.find("-r") != std::string::npos) return ROLE_RIGHT;
    if (l == "atom l" || l == "turtle beach atom" || ends_with(l, " l") || l.find("(l)") != std::string::npos || l.find("left") != std::string::npos || l.find("_l") != std::string::npos || l.find("-l") != std::string::npos) return ROLE_LEFT;
    return -1;
}

bool try_open_and_identify(int role, int &outFd, std::string &outName, std::string &outPath, std::map<int, AbsInfoCache> &outAbs, const std::string &ex = "", int *den = nullptr, int *iden = nullptr) {
    DIR *dir = opendir("/dev/input");
    if (!dir) { if (den && (errno == EACCES || errno == EPERM)) *den += 1; return false; }
    int fbFd = -1; std::string fbName, fbPath; std::map<int, AbsInfoCache> fbAbs; bool found = false;
    struct dirent *entry;
    while ((entry = readdir(dir)) != nullptr) {
        std::string fn = entry->d_name; if (fn.rfind("event", 0) != 0) continue;
        std::string path = "/dev/input/" + fn; if (!ex.empty() && path == ex) continue;
        int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK);
        if (fd < 0) { if (den && (errno == EACCES || errno == EPERM)) *den += 1; continue; }
        struct input_id id{};
        if (ioctl(fd, EVIOCGID, &id) < 0) { if (iden && (errno == EACCES || errno == EPERM)) *iden += 1; close(fd); continue; }
        if (id.vendor == VIRTUAL_VENDOR && id.product == VIRTUAL_PRODUCT) { close(fd); continue; }
        std::vector<unsigned char> kb(96, 0);
        if (ioctl(fd, EVIOCGBIT(EV_KEY, kb.size()), kb.data()) < 0 || !has_gamepad_key(kb)) { close(fd); continue; }
        std::vector<char> nb(256, 0); std::string devName = "Gamepad";
        if (ioctl(fd, EVIOCGNAME(nb.size() - 1), nb.data()) >= 0) devName = std::string(nb.data());
        if (to_lower(devName).find("joyncon virtual") != std::string::npos) { close(fd); continue; }
fd; ctx.grabbed = true; ctx.name = name; ctx.path = path; ctx.absInfo = absInfo; ctx.rawCodesJson = codesJson; }
if (ctx.th.joinable()) ctx.th.join(); ctx.running = true; ctx.th = std::thread(reader_loop, &ctx, role);
}
for (int i = 0; i < 10 && g_supervisor_running.load(); i++) usleep(100 * 1000);
}
}
} // namespace
extern "C" {
JNIEXPORT jstring JNICALL Java_com_eastonseidel_joyncon_shizuku_UInputBridgeService_nativeScanRawDevices(JNIEnv *env, jobject) {
std::ostringstream out; out << "{"; bool first = true; std::string usedPath;
for (int role = 0; role < 2; role++) {
int fd = -1; std::string name, path; std::map<int, AbsInfoCache> absInfo;
if (!try_open_and_identify(role, fd, name, path, absInfo, usedPath)) continue;
usedPath = path; std::string codes = enumerate_codes_json(fd); close(fd);
if (!first) out << ","; first = false;
out << """ << (role == ROLE_LEFT ? "left" : "right") << "":{"name":"" << json_escape(name) << "","codes":" << codes << "}";
}
out << "}"; return env->NewStringUTF(out.str().c_str());
}
JNIEXPORT jboolean JNICALL Java_com_eastonseidel_joyncon_shizuku_UInputBridgeService_nativeStartMerge(JNIEnv *env, jobject, jstring mappingJson) {
const char *chars = env->GetStringUTFChars(mappingJson, nullptr); parse_mapping(chars ? chars : "");
if (chars) env->ReleaseStringUTFChars(mappingJson, chars);
if (g_uinput_fd < 0 && !create_uinput_device()) return JNI_FALSE;
if (!g_supervisor_running.exchange(true)) g_supervisor_thread = std::thread(supervisor_loop);
return JNI_TRUE;
}
JNIEXPORT void JNICALL Java_com_eastonseidel_joyncon_shizuku_UInputBridgeService_nativeUpdateMapping(JNIEnv *env, jobject, jstring mappingJson) {
const char *chars = env->GetStringUTFChars(mappingJson, nullptr); parse_mapping(chars ? chars : "");
if (chars) env->ReleaseStringUTFChars(mappingJson, chars);
}
JNIEXPORT void JNICALL Java_com_eastonseidel_joyncon_shizuku_UInputBridgeService_nativeStopMerge(JNIEnv *, jobject) {
g_supervisor_running = false; if (g_supervisor_thread.joinable()) g_supervisor_thread.join();
release_device(g_left); release_device(g_right); destroy_uinput_device();
g_dpad_up = g_dpad_down = g_dpad_left = g_dpad_right = false;
}
JNIEXPORT jboolean JNICALL Java_com_eastonseidel_joyncon_shizuku_UInputBridgeService_nativeIsUinputWritable(JNIEnv *, jobject) {
int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK); if (fd < 0) return JNI_FALSE; close(fd); return JNI_TRUE;
}
JNIEXPORT jboolean JNICALL Java_com_eastonseidel_joyncon_shizuku_UInputBridgeService_nativeIsEvdevReadable(JNIEnv *, jobject) {
DIR *dir = opendir("/dev/input"); if (!dir) return JNI_FALSE; bool any = false; struct dirent *entry;
while ((entry = readdir(dir)) != nullptr) {
std::string fname = entry->d_name; if (fname.rfind("event", 0) != 0) continue;
int fd = open(("/dev/input/" + fname).c_str(), O_RDONLY | O_NONBLOCK); if (fd >= 0) { any = true; close(fd); break; }
}
closedir(dir); return any ? JNI_TRUE : JNI_FALSE;
}
JNIEXPORT jstring JNICALL Java_com_eastonseidel_joyncon_shizuku_UInputBridgeService_nativeGetStatusJson(JNIEnv *env, jobject) {
std::ostringstream out; out << "{";
{ std::lock_guardstd::mutex l(g_state_mutex);
out << ""left":{"grabbed":" << (g_left.grabbed.load() ? "true" : "false") << ","name":"" << json_escape(g_left.name) << "","rawCodes":" << (g_left.rawCodesJson.empty() ? "[]" : g_left.rawCodesJson) << "},";
out << ""right":{"grabbed":" << (g_right.grabbed.load() ? "true" : "false") << ","name":"" << json_escape(g_right.name) << "","rawCodes":" << (g_right.rawCodesJson.empty() ? "[]" : g_right.rawCodesJson) << "},";
out << ""uinputActive":" << (g_uinput_active.load() ? "true" : "false") << ","detail":"" << json_escape(g_last_error) << """; }
out << "}"; return env->NewStringUTF(out.str().c_str());
}
} // extern "C"
