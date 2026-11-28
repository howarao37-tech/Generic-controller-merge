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

constexpr int VENDOR_NINTENDO = 0x057e;
constexpr int PRODUCT_JOYCON_L = 0x2006;
constexpr int PRODUCT_JOYCON_R = 0x2007;
constexpr int VIRTUAL_VENDOR = 0x0ee2;
constexpr int VIRTUAL_PRODUCT = 0x0001;
constexpr int ROLE_LEFT = 0;
constexpr int ROLE_RIGHT = 1;

std::string to_lower(const std::string &s) {
    std::string out = s;
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return std::tolower(c); });
    return out;
}

bool ends_with(const std::string &s, const std::string &suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string json_escape(const std::string &in) {
    std::string out;
    out.reserve(in.size());
    for (char c : in) {
        if (c == '"' || c == '\\') out += '\\';
        if ((unsigned char) c < 0x20) continue;
        out += c;
    }
    return out;
}

struct AbsInfoCache {
    int minVal = 0;
    int maxVal = 0;
    bool known = false;
};

struct DeviceCtx {
    std::atomic<int> fd{-1};
    std::atomic<bool> grabbed{false};
    std::atomic<bool> running{false};
    std::string name;
    std::string path;
    std::string rawCodesJson = "[]";
    std::map<int, AbsInfoCache> absInfo;
    std::thread th;
};

struct StickCal {
    int deadzonePercent = 12;
    bool invertX = false;
    bool invertY = false;
};

struct MapEntry {
    int role;
    int rawType;
    int rawCode;
    std::string output;
};

enum class OutKind { KEY, DPAD_UP, DPAD_DOWN, DPAD_LEFT, DPAD_RIGHT, STICK_LX, STICK_LY, STICK_RX, STICK_RY,
                      TRIGGER_L_AXIS, TRIGGER_R_AXIS };

struct OutputSpec {
    OutKind kind;
    int keyCode = 0;
};

DeviceCtx g_left, g_right;
std::mutex g_state_mutex;

int g_uinput_fd = -1;
std::atomic<bool> g_uinput_active{false};
std::string g_last_error;

std::vector<MapEntry> g_mapping;
StickCal g_leftCal, g_rightCal;
std::mutex g_mapping_mutex;

std::atomic<bool> g_dpad_up{false}, g_dpad_down{false}, g_dpad_left{false}, g_dpad_right{false};

std::atomic<bool> g_supervisor_running{false};
std::thread g_supervisor_thread;

const std::map<std::string, OutputSpec> &output_table() {
    static const std::map<std::string, OutputSpec> table = {
        {"BUTTON_A", {OutKind::KEY, BTN_SOUTH}},
        {"BUTTON_B", {OutKind::KEY, BTN_EAST}},
        {"BUTTON_X", {OutKind::KEY, BTN_NORTH}},
        {"BUTTON_Y", {OutKind::KEY, BTN_WEST}},
        {"BUMPER_L", {OutKind::KEY, BTN_TL}},
        {"BUMPER_R", {OutKind::KEY, BTN_TR}},
        {"TRIGGER_ZL", {OutKind::KEY, BTN_TL2}},
        {"TRIGGER_ZR", {OutKind::KEY, BTN_TR2}},
        {"TRIGGER_ZL_AXIS", {OutKind::TRIGGER_L_AXIS, 0}},
        {"TRIGGER_ZR_AXIS", {OutKind::TRIGGER_R_AXIS, 0}},
        {"BUTTON_MINUS", {OutKind::KEY, BTN_SELECT}},
        {"BUTTON_PLUS", {OutKind::KEY, BTN_START}},
        {"BUTTON_HOME", {OutKind::KEY, BTN_MODE}},
        {"BUTTON_CAPTURE", {OutKind::KEY, BTN_Z}},
        {"STICK_L_CLICK", {OutKind::KEY, BTN_THUMBL}},
        {"STICK_R_CLICK", {OutKind::KEY, BTN_THUMBR}},
        {"RAIL_SL_LEFT", {OutKind::KEY, BTN_TRIGGER_HAPPY1}},
        {"RAIL_SR_LEFT", {OutKind::KEY, BTN_TRIGGER_HAPPY2}},
        {"RAIL_SL_RIGHT", {OutKind::KEY, BTN_TRIGGER_HAPPY3}},
        {"RAIL_SR_RIGHT", {OutKind::KEY, BTN_TRIGGER_HAPPY4}},
        {"DPAD_UP", {OutKind::DPAD_UP, 0}},
        {"DPAD_DOWN", {OutKind::DPAD_DOWN, 0}},
        {"DPAD_LEFT", {OutKind::DPAD_LEFT, 0}},
        {"DPAD_RIGHT", {OutKind::DPAD_RIGHT, 0}},
        {"LEFT_STICK_X", {OutKind::STICK_LX, 0}},
        {"LEFT_STICK_Y", {OutKind::STICK_LY, 0}},
        {"RIGHT_STICK_X", {OutKind::STICK_RX, 0}},
        {"RIGHT_STICK_Y", {OutKind::STICK_RY, 0}},
    };
    return table;
}

bool output_spec_for(const std::string &name, OutputSpec &out) {
    auto &table = output_table();
    auto it = table.find(name);
    if (it == table.end()) return false;
    out = it->second;
    return true;
}

std::string key_name(int code) {
    static const std::map<int, std::string> names = {
        {BTN_SOUTH, "BTN_SOUTH"}, {BTN_EAST, "BTN_EAST"}, {BTN_C, "BTN_C"}, {BTN_NORTH, "BTN_NORTH"},
        {BTN_WEST, "BTN_WEST"}, {BTN_Z, "BTN_Z"}, {BTN_TL, "BTN_TL"}, {BTN_TR, "BTN_TR"},
        {BTN_TL2, "BTN_TL2"}, {BTN_TR2, "BTN_TR2"}, {BTN_SELECT, "BTN_SELECT"}, {BTN_START, "BTN_START"},
        {BTN_MODE, "BTN_MODE"}, {BTN_THUMBL, "BTN_THUMBL"}, {BTN_THUMBR, "BTN_THUMBR"},
        {BTN_DPAD_UP, "BTN_DPAD_UP"}, {BTN_DPAD_DOWN, "BTN_DPAD_DOWN"}, {BTN_DPAD_LEFT, "BTN_DPAD_LEFT"},
        {BTN_DPAD_RIGHT, "BTN_DPAD_RIGHT"}, {BTN_TRIGGER_HAPPY1, "BTN_TRIGGER_HAPPY1"},
        {BTN_TRIGGER_HAPPY2, "BTN_TRIGGER_HAPPY2"}, {BTN_TRIGGER_HAPPY3, "BTN_TRIGGER_HAPPY3"},
        {BTN_TRIGGER_HAPPY4, "BTN_TRIGGER_HAPPY4"},
    };
    auto it = names.find(code);
    if (it != names.end()) return it->second;
    return "KEY_" + std::to_string(code);
}

std::string abs_name(int code) {
    static const std::map<int, std::string> names = {
        {ABS_X, "ABS_X"}, {ABS_Y, "ABS_Y"}, {ABS_Z, "ABS_Z"}, {ABS_RX, "ABS_RX"}, {ABS_RY, "ABS_RY"},
        {ABS_RZ, "ABS_RZ"}, {ABS_HAT0X, "ABS_HAT0X"}, {ABS_HAT0Y, "ABS_HAT0Y"},
    };
    auto it = names.find(code);
    if (it != names.end()) return it->second;
    return "ABS_" + std::to_string(code);
}

std::string extract_str(const std::string &s, const std::string &key) {
    auto pos = s.find("\"" + key + "\":\"");
    if (pos == std::string::npos) return "";
    pos += key.size() + 4;
    auto end = s.find('"', pos);
    if (end == std::string::npos) return "";
    return s.substr(pos, end - pos);
}

long extract_int(const std::string &s, const std::string &key) {
    auto pos = s.find("\"" + key + "\":");
    if (pos == std::string::npos) return 0;
    pos += key.size() + 3;
    size_t end = pos;
    while (end < s.size() && (isdigit((unsigned char) s[end]) || s[end] == '-')) end++;
    if (end == pos) return 0;
    return strtol(s.substr(pos, end - pos).c_str(), nullptr, 10);
}

bool extract_bool(const std::string &s, const std::string &key) {
    auto pos = s.find("\"" + key + "\":");
    if (pos == std::string::npos) return false;
    pos += key.size() + 3;
    return s.compare(pos, 4, "true") == 0;
}

void parse_mapping(const std::string &json) {
    std::vector<MapEntry> newMapping;
    auto entriesPos = json.find("\"entries\":[");
    if (entriesPos != std::string::npos) {
        size_t i = entriesPos + strlen("\"entries\":[");
        int depth = 0;
        size_t objStart = std::string::npos;
        while (i < json.size()) {
            char c = json[i];
            if (c == '{') {
                if (depth == 0) objStart = i;
                depth++;
            } else if (c == '}') {
                depth--;
                if (depth == 0 && objStart != std::string::npos) {
                    std::string obj = json.substr(objStart, i - objStart + 1);
                    MapEntry e{};
                    e.role = (extract_str(obj, "role") == "RIGHT") ? ROLE_RIGHT : ROLE_LEFT;
                    e.rawType = (extract_str(obj, "rawType") == "ABS") ? 1 : 0;
                    e.rawCode = (int) extract_int(obj, "rawCode");
                    e.output = extract_str(obj, "output");
                    newMapping.push_back(e);
                    objStart = std::string::npos;
                }
            } else if (c == ']' && depth == 0) {
                break;
            }
            i++;
        }
    }

    auto parse_cal = [&](const std::string &key) {
        StickCal cal;
        auto pos = json.find("\"" + key + "\":{");
        if (pos != std::string::npos) {
            auto end = json.find('}', pos);
            if (end != std::string::npos) {
                std::string chunk = json.substr(pos, end - pos + 1);
                cal.deadzonePercent = (int) extract_int(chunk, "deadzone");
                cal.invertX = extract_bool(chunk, "invertX");
                cal.invertY = extract_bool(chunk, "invertY");
            }
        }
        return cal;
    };
    StickCal lc = parse_cal("leftCal");
    StickCal rc = parse_cal("rightCal");

    std::lock_guard<std::mutex> lock(g_mapping_mutex);
    g_mapping = std::move(newMapping);
    g_leftCal = lc;
    g_rightCal = rc;
}

std::string enumerate_codes_json(int fd) {
    std::ostringstream out;
    out << "[";
    bool first = true;
    std::vector<unsigned char> keybits(96, 0);
    if (ioctl(fd, EVIOCGBIT(EV_KEY, keybits.size()), keybits.data()) >= 0) {
        for (int code = 0; code < 768; code++) {
            if ((keybits.at(code / 8) >> (code % 8)) & 1) {
                if (!first) out << ",";
                first = false;
                out << "{\"type\":\"KEY\",\"code\":" << code << ",\"name\":\"" << json_escape(key_name(code)) << "\"}";
            }
        }
    }
    std::vector<unsigned char> absbits(8, 0);
    if (ioctl(fd, EVIOCGBIT(EV_ABS, absbits.size()), absbits.data()) >= 0) {
        for (int code = 0; code < 64; code++) {
            if ((absbits.at(code / 8) >> (code % 8)) & 1) {
                if (!first) out << ",";
                first = false;
                out << "{\"type\":\"ABS\",\"code\":" << code << ",\"name\":\"" << json_escape(abs_name(code)) << "\"}";
            }
        }
    }
    out << "]";
    return out.str();
}

bool has_gamepad_key(const std::vector<unsigned char> &keybits) {
    auto test_bit = [&](int code) {
