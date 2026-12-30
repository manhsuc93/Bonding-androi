#include <jni.h>
#include <android/log.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#define LOG_TAG "SRTLA-JNI"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

extern "C" {
int srtla_start_android(const char *listen_port, const char *srtla_host,
                        const char *srtla_port, const char *ips_file);
void srtla_stop_android(void);
void srtla_set_network_socket(const char *virtual_ip, const char *real_ip,
                              int network_type, int socket_fd);
void srtla_set_relay_socket(const char *virtual_ip, const char *relay_ip,
                            int relay_port, int socket_fd, const char *name);
int srtla_get_connection_count(void);
int srtla_get_active_connection_count(void);
int srtla_get_total_in_flight_packets(void);
int srtla_get_total_window_size(void);
int srtla_is_reconnecting(void);
void srtla_clear_reconnecting(void);
int srtla_get_connection_details(char *buffer, int buffer_size);
int srtla_get_connection_bitrates(double *bitrates_mbps, char connection_types[][16],
                                  char connection_ips[][64], int *load_percentages,
                                  int max_connections);
int srtla_get_connection_window_data(double *bitrates_mbps, char connection_types[][16],
                                     char connection_ips[][64], int *load_percentages,
                                     int *window_sizes, int *inflight_packets,
                                     int max_connections);
extern int do_update_conns;
}

namespace {
constexpr int kMaxConnections = 64;
std::mutex g_state_mutex;
std::mutex g_fd_mutex;
std::thread g_worker;
std::atomic<bool> g_running{false};
std::atomic<bool> g_stop_requested{false};
std::atomic<int> g_retry_count{0};
std::unordered_set<int> g_java_owned_fds;

struct StartArgs {
    std::string listen_port;
    std::string host;
    std::string port;
    std::string ips_file;
};

void workerMain(StartArgs args) {
    LOGI("Starting SRTLA worker: receiver=%s:%s listen=%s",
         args.host.c_str(), args.port.c_str(), args.listen_port.c_str());
    const int result = srtla_start_android(args.listen_port.c_str(), args.host.c_str(),
                                           args.port.c_str(), args.ips_file.c_str());
    if (result != 0 && !g_stop_requested.load()) {
        ++g_retry_count;
        LOGE("SRTLA worker exited with code %d", result);
    } else {
        LOGI("SRTLA worker stopped (result=%d)", result);
    }
    g_running.store(false);
}

jstring toJString(JNIEnv *env, const std::string &value) {
    return env->NewStringUTF(value.c_str());
}

std::vector<double> getBitrates(std::vector<std::string> *types = nullptr,
                                std::vector<std::string> *ips = nullptr,
                                std::vector<int> *loads = nullptr,
                                std::vector<int> *windows = nullptr,
                                std::vector<int> *inflight = nullptr) {
    double rates[kMaxConnections] = {};
    char nativeTypes[kMaxConnections][16] = {};
    char nativeIps[kMaxConnections][64] = {};
    int nativeLoads[kMaxConnections] = {};
    int nativeWindows[kMaxConnections] = {};
    int nativeInflight[kMaxConnections] = {};

    const int count = srtla_get_connection_window_data(
        rates, nativeTypes, nativeIps, nativeLoads, nativeWindows, nativeInflight,
        kMaxConnections);
    const int safeCount = std::max(0, std::min(count, kMaxConnections));
    std::vector<double> result;
    result.reserve(safeCount);
    for (int i = 0; i < safeCount; ++i) {
        result.push_back(rates[i]);
        if (types) types->emplace_back(nativeTypes[i]);
        if (ips) ips->emplace_back(nativeIps[i]);
        if (loads) loads->push_back(nativeLoads[i]);
        if (windows) windows->push_back(nativeWindows[i]);
        if (inflight) inflight->push_back(nativeInflight[i]);
    }
    return result;
}

jdoubleArray makeDoubleArray(JNIEnv *env, const std::vector<double> &values) {
    jdoubleArray out = env->NewDoubleArray(static_cast<jsize>(values.size()));
    if (out && !values.empty()) env->SetDoubleArrayRegion(out, 0, values.size(), values.data());
    return out;
}
jintArray makeIntArray(JNIEnv *env, const std::vector<int> &values) {
    jintArray out = env->NewIntArray(static_cast<jsize>(values.size()));
    if (out && !values.empty()) env->SetIntArrayRegion(out, 0, values.size(), values.data());
    return out;
}
jobjectArray makeStringArray(JNIEnv *env, const std::vector<std::string> &values) {
    jclass stringClass = env->FindClass("java/lang/String");
    if (!stringClass) return nullptr;
    jobjectArray out = env->NewObjectArray(static_cast<jsize>(values.size()), stringClass, nullptr);
    if (!out) return nullptr;
    for (jsize i = 0; i < static_cast<jsize>(values.size()); ++i) {
        jstring item = env->NewStringUTF(values[i].c_str());
        env->SetObjectArrayElement(out, i, item);
        env->DeleteLocalRef(item);
    }
    return out;
}
} // namespace

// Called by srtla_send.c before deciding whether it owns/closes a descriptor.
extern "C" int srtla_is_java_owned_fd(int fd) {
    std::lock_guard<std::mutex> lock(g_fd_mutex);
    return g_java_owned_fds.count(fd) ? 1 : 0;
}

// The C sender calls this callback after observing the first SRTLA connection.
extern "C" void srtla_on_connection_established(void) {
    LOGI("SRTLA connection established");
}

extern "C" JNIEXPORT jint JNICALL
Java_com_dimadesu_bondbunny_NativeSrtlaJni_startSrtlaNative(
        JNIEnv *env, jclass, jstring listenPort, jstring srtlaHost,
        jstring srtlaPort, jstring ipsFile) {
    if (!listenPort || !srtlaHost || !srtlaPort || !ipsFile) return -1;
    StartArgs args;
    const char *v = env->GetStringUTFChars(listenPort, nullptr);
    args.listen_port = v ? v : ""; if (v) env->ReleaseStringUTFChars(listenPort, v);
    v = env->GetStringUTFChars(srtlaHost, nullptr);
    args.host = v ? v : ""; if (v) env->ReleaseStringUTFChars(srtlaHost, v);
    v = env->GetStringUTFChars(srtlaPort, nullptr);
    args.port = v ? v : ""; if (v) env->ReleaseStringUTFChars(srtlaPort, v);
    v = env->GetStringUTFChars(ipsFile, nullptr);
    args.ips_file = v ? v : ""; if (v) env->ReleaseStringUTFChars(ipsFile, v);

    std::lock_guard<std::mutex> lock(g_state_mutex);
    if (g_running.load()) return -2;
    if (g_worker.joinable()) g_worker.join();
    g_stop_requested.store(false);
    g_running.store(true);
    try {
        g_worker = std::thread(workerMain, std::move(args));
    } catch (...) {
        g_running.store(false);
        LOGE("Could not create SRTLA worker thread");
        return -3;
    }
    return 0;
}

extern "C" JNIEXPORT jint JNICALL
Java_com_dimadesu_bondbunny_NativeSrtlaJni_stopSrtlaNative(JNIEnv *, jclass) {
    g_stop_requested.store(true);
    srtla_stop_android();
    std::thread worker;
    {
        std::lock_guard<std::mutex> lock(g_state_mutex);
        if (g_worker.joinable()) worker = std::move(g_worker);
    }
    if (worker.joinable()) worker.join();
    g_running.store(false);
    return 0;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_dimadesu_bondbunny_NativeSrtlaJni_isRunningSrtlaNative(JNIEnv *, jclass) {
    return g_running.load() ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jint JNICALL
Java_com_dimadesu_bondbunny_NativeSrtlaJni_getRetryCount(JNIEnv *, jclass) {
    return g_retry_count.load();
}
extern "C" JNIEXPORT jint JNICALL
Java_com_dimadesu_bondbunny_NativeSrtlaJni_getConnectionCount(JNIEnv *, jclass) {
    return srtla_get_connection_count();
}
extern "C" JNIEXPORT jint JNICALL
Java_com_dimadesu_bondbunny_NativeSrtlaJni_getActiveConnectionCount(JNIEnv *, jclass) {
    return srtla_get_active_connection_count();
}
extern "C" JNIEXPORT jint JNICALL
Java_com_dimadesu_bondbunny_NativeSrtlaJni_getTotalInFlightPackets(JNIEnv *, jclass) {
    return srtla_get_total_in_flight_packets();
}
extern "C" JNIEXPORT jstring JNICALL
Java_com_dimadesu_bondbunny_NativeSrtlaJni_getAllStats(JNIEnv *env, jclass) {
    char buffer[8192] = {};
    const int written = srtla_get_connection_details(buffer, sizeof(buffer));
    if (written < 0) return toJString(env, "No native SRTLA connections");
    return toJString(env, buffer);
}
extern "C" JNIEXPORT jdoubleArray JNICALL
Java_com_dimadesu_bondbunny_NativeSrtlaJni_getConnectionBitrates(JNIEnv *env, jclass) {
    return makeDoubleArray(env, getBitrates());
}
extern "C" JNIEXPORT jobjectArray JNICALL
Java_com_dimadesu_bondbunny_NativeSrtlaJni_getConnectionTypes(JNIEnv *env, jclass) {
    std::vector<std::string> values; getBitrates(&values);
    return makeStringArray(env, values);
}
extern "C" JNIEXPORT jobjectArray JNICALL
Java_com_dimadesu_bondbunny_NativeSrtlaJni_getConnectionIPs(JNIEnv *env, jclass) {
    std::vector<std::string> values; getBitrates(nullptr, &values);
    return makeStringArray(env, values);
}
extern "C" JNIEXPORT jintArray JNICALL
Java_com_dimadesu_bondbunny_NativeSrtlaJni_getConnectionLoadPercentages(JNIEnv *env, jclass) {
    std::vector<int> values; getBitrates(nullptr, nullptr, &values);
    return makeIntArray(env, values);
}
extern "C" JNIEXPORT jintArray JNICALL
Java_com_dimadesu_bondbunny_NativeSrtlaJni_getConnectionWindowSizes(JNIEnv *env, jclass) {
    std::vector<int> values; getBitrates(nullptr, nullptr, nullptr, &values);
    return makeIntArray(env, values);
}
extern "C" JNIEXPORT jintArray JNICALL
Java_com_dimadesu_bondbunny_NativeSrtlaJni_getConnectionInFlightPackets(JNIEnv *env, jclass) {
    std::vector<int> values; getBitrates(nullptr, nullptr, nullptr, nullptr, &values);
    return makeIntArray(env, values);
}
extern "C" JNIEXPORT jbooleanArray JNICALL
Java_com_dimadesu_bondbunny_NativeSrtlaJni_getConnectionActiveStatus(JNIEnv *env, jclass) {
    std::vector<int> inflight; getBitrates(nullptr, nullptr, nullptr, nullptr, &inflight);
    jbooleanArray out = env->NewBooleanArray(static_cast<jsize>(inflight.size()));
    if (!out || inflight.empty()) return out;
    std::vector<jboolean> flags; flags.reserve(inflight.size());
    for (int value : inflight) flags.push_back(value > 0 ? JNI_TRUE : JNI_FALSE);
    env->SetBooleanArrayRegion(out, 0, flags.size(), flags.data());
    return out;
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_dimadesu_bondbunny_NativeSrtlaJni_isConnected(JNIEnv *, jclass) {
    return srtla_get_active_connection_count() > 0 ? JNI_TRUE : JNI_FALSE;
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_dimadesu_bondbunny_NativeSrtlaJni_isRetrying(JNIEnv *, jclass) {
    return srtla_is_reconnecting() ? JNI_TRUE : JNI_FALSE;
}
extern "C" JNIEXPORT void JNICALL
Java_com_dimadesu_bondbunny_NativeSrtlaJni_notifyNetworkChange(JNIEnv *, jclass) {
    do_update_conns = 1;
}
extern "C" JNIEXPORT void JNICALL
Java_com_dimadesu_bondbunny_NativeSrtlaJni_setNetworkSocket(
        JNIEnv *env, jclass, jstring virtualIp, jstring realIp, jint networkType, jint socketFd) {
    if (!virtualIp || !realIp || socketFd < 0) return;
    const char *vip = env->GetStringUTFChars(virtualIp, nullptr);
    const char *rip = env->GetStringUTFChars(realIp, nullptr);
    if (vip && rip) srtla_set_network_socket(vip, rip, networkType, socketFd);
    if (vip) env->ReleaseStringUTFChars(virtualIp, vip);
    if (rip) env->ReleaseStringUTFChars(realIp, rip);
}
extern "C" JNIEXPORT void JNICALL
Java_com_dimadesu_bondbunny_NativeSrtlaJni_setRelaySocket(
        JNIEnv *env, jclass, jstring virtualIp, jstring relayIp, jint relayPort,
        jint socketFd, jstring name) {
    if (!virtualIp || !relayIp || socketFd < 0) return;
    const char *vip = env->GetStringUTFChars(virtualIp, nullptr);
    const char *rip = env->GetStringUTFChars(relayIp, nullptr);
    const char *label = name ? env->GetStringUTFChars(name, nullptr) : nullptr;
    if (vip && rip) srtla_set_relay_socket(vip, rip, relayPort, socketFd, label ? label : "RELAY");
    if (vip) env->ReleaseStringUTFChars(virtualIp, vip);
    if (rip) env->ReleaseStringUTFChars(relayIp, rip);
    if (label) env->ReleaseStringUTFChars(name, label);
}
extern "C" JNIEXPORT jint JNICALL
Java_com_dimadesu_bondbunny_NativeSrtlaJni_createUdpSocketNative(JNIEnv *, jclass) {
    const int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) { LOGE("UDP socket() failed: %s", strerror(errno)); return -1; }
    std::lock_guard<std::mutex> lock(g_fd_mutex);
    g_java_owned_fds.insert(fd);
    return fd;
}
extern "C" JNIEXPORT void JNICALL
Java_com_dimadesu_bondbunny_NativeSrtlaJni_closeSocketNative(JNIEnv *, jclass, jint socketFd) {
    if (socketFd < 0) return;
    {
        std::lock_guard<std::mutex> lock(g_fd_mutex);
        g_java_owned_fds.erase(socketFd);
    }
    close(socketFd);
}
