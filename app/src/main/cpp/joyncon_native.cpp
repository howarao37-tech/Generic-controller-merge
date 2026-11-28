bool has_gamepad_key(const std::vector<unsigned char> &keybits) {
    auto test = [&](int c) { size_t idx = (size_t)(c / 8); return idx < keybits.size() && ((keybits.at(idx) >> (c % 8)) & 1) != 0; };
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

bool try_open_and_identify(int role, int &outFd, std::string &outName, std::string &outPath, std::map<int, AbsInfoCache> &outAbs, const std::string &excludePath = "", int *outDenied = nullptr, int *outIoctlDenied = nullptr) {
    DIR *dir = opendir("/dev/input");
    if (!dir) { if (outDenied && (errno == EACCES || errno == EPERM)) *outDenied += 1; return false; }
    int fbFd = -1; std::string fbName, fbPath; std::map<int, AbsInfoCache> fbAbs; bool found = false;
    struct dirent *entry;
    while ((entry = readdir(dir)) != nullptr) {
        std::string fname = entry->d_name;
        if (fname.rfind("event", 0) != 0) continue;
        std::string path = "/dev/input/" + fname;
        if (!excludePath.empty() && path == excludePath) continue;
        int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK);
        if (fd < 0) { if (outDenied && (errno == EACCES || errno == EPERM)) *outDenied += 1; continue; }
        struct input_id id{};
        if (ioctl(fd, EVIOCGID, &id) < 0) { if (outIoctlDenied && (errno == EACCES || errno == EPERM)) *outIoctlDenied += 1; close(fd); continue; }
        if (id.vendor == VIRTUAL_VENDOR && id.product == VIRTUAL_PRODUCT) { close(fd); continue; }
        std::vector<unsigned char> keybits(96, 0);
        if (ioctl(fd, EVIOCGBIT(EV_KEY, keybits.size()), keybits.data()) < 0 || !has_gamepad_key(keybits)) { close(fd); continue; }
        std::vector<char> nameBuf(256, 0); std::string devName = "Gamepad";
        if (ioctl(fd, EVIOCGNAME(nameBuf.size() - 1), nameBuf.data()) >= 0) devName = std::string(nameBuf.data());
        if (to_lower(devName).find("joyncon virtual") != std::string::npos) { close(fd); continue; }
        int det = (id.vendor == VENDOR_NINTENDO && id.product == PRODUCT_JOYCON_L) ? ROLE_LEFT : (id.vendor == VENDOR_NINTENDO && id.product == PRODUCT_JOYCON_R) ? ROLE_RIGHT : infer_role_from_name(devName);
        if (det != -1 && det != role) { close(fd); continue; }
        std::map<int, AbsInfoCache> absInfo;
        for (int c : {ABS_X, ABS_Y, ABS_Z, ABS_RX, ABS_RY, ABS_RZ, ABS_HAT0X, ABS_HAT0Y}) {
            struct input_absinfo info{}; if (ioctl(fd, EVIOCGABS(c), &info) >= 0) absInfo.insert({c, {info.minimum, info.maximum, true}});
        }
        if (det == role) {
            if (fbFd >= 0) close(fbFd);
            outFd = fd; outName = devName; outPath = path; outAbs = absInfo; found = true; break;
        } else if (fbFd < 0) { fbFd = fd; fbName = devName; fbPath = path; fbAbs = absInfo; }
        else close(fd);
    }
    closedir(dir);
    if (!found && fbFd >= 0) { outFd = fbFd; outName = fbName; outPath = fbPath; outAbs = fbAbs; found = true; }
    return found;
}

void emit(int type, int code, int value) {
    if (g_uinput_fd < 0) return;
    struct input_event ev{}; ev.type = type; ev.code = code; ev.value = value;
    ssize_t w = write(g_uinput_fd, &ev, sizeof(ev)); (void) w;
}
void update_hat_x() { emit(EV_ABS, ABS_HAT0X, g_dpad_right.load() ? 1 : (g_dpad_left.load() ? -1 : 0)); emit(EV_SYN, SYN_REPORT, 0); }
void update_hat_y() { emit(EV_ABS, ABS_HAT0Y, g_dpad_down.load() ? 1 : (g_dpad_up.load() ? -1 : 0)); emit(EV_SYN, SYN_REPORT, 0); }
std::string find_output_for(int role, int rawType, int code) {
    std::lock_guard<std::mutex> lock(g_mapping_mutex);
    for (auto &e : g_mapping) if (e.role == role && e.rawType == rawType && e.rawCode == code) return e.output;
    return "";
}
void handle_key(int role, int code, int value) {
    if (value == 2) return;
    std::string outName = find_output_for(role, 0, code); if (outName.empty() || outName == "UNMAPPED") return;
    OutputSpec spec; if (!output_spec_for(outName, spec)) return;
    bool p = value != 0;
    if (spec.kind == OutKind::KEY) { emit(EV_KEY, spec.keyCode, p ? 1 : 0); emit(EV_SYN, SYN_REPORT, 0); }
    else if (spec.kind == OutKind::DPAD_UP) { g_dpad_up = p; update_hat_y(); }
    else if (spec.kind == OutKind::DPAD_DOWN) { g_dpad_down = p; update_hat_y(); }
    else if (spec.kind == OutKind::DPAD_LEFT) { g_dpad_left = p; update_hat_x(); }
    else if (spec.kind == OutKind::DPAD_RIGHT) { g_dpad_right = p; update_hat_x(); }
    else if (spec.kind == OutKind::TRIGGER_L_AXIS) { emit(EV_ABS, ABS_Z, p ? 255 : 0); emit(EV_SYN, SYN_REPORT, 0); }
    else if (spec.kind == OutKind::TRIGGER_R_AXIS) { emit(EV_ABS, ABS_RZ, p ? 255 : 0); emit(EV_SYN, SYN_REPORT, 0); }
}
absInfo, usedPath)) continue;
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
