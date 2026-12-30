// Adapted from John Howard's SpeedEditorHID (hid_device.h and hid_device.cpp).
// https://github.com/John-Howard/PythonSpeedEditor/tree/28057b42598420262bb2eb5fdf61f2441fd64b69/plugin/src
// Feature reports use the IOHIDDeviceRef already open for input.

#pragma once

#include <IOKit/hid/IOHIDManager.h>
#include <cstdint>
#include <cstring>

namespace speededitor {
class SpeedEditorHID {
public:
    enum class State {
        Disconnected,
        Authenticating,
        Connected,
    };


    explicit SpeedEditorHID(IOHIDDeviceRef device) : dev(device) {}
    bool authenticate();
    bool transport_ok() const { return ok; }

private:
    // Authentication helpers
    static uint64_t rol8(uint64_t value);
    static uint64_t rol8n(uint64_t value, int n);
    static uint64_t calculateResponse(uint64_t challenge);


    void sendFeatureReport(const uint8_t* data, size_t len) {
        if (ok)
            ok = IOHIDDeviceSetReport(dev, kIOHIDReportTypeFeature, data[0], data, len) == kIOReturnSuccess;
    }

    int recvFeatureReport(uint8_t reportId, uint8_t* buf, size_t len) {
        CFIndex size = len;
        buf[0] = reportId;
        if (ok)
            ok = IOHIDDeviceGetReport(dev, kIOHIDReportTypeFeature, reportId, buf, &size) == kIOReturnSuccess && size == CFIndex(len);
        return ok ? int(size) : -1;
    }

    IOHIDDeviceRef dev;
    State state = State::Disconnected;
    bool ok = true;
};


// ── Authentication tables (from smunaut's reverse-engineering) ──────

static const uint64_t AUTH_EVEN[] = {
    0x3AE1206F97C10BC8ULL, 0x2A9AB32BEBF244C6ULL,
    0x20A6F8B8DF9ADF0AULL, 0xAF80ECE52CFC1719ULL,
    0xEC2EE2F7414FD151ULL, 0xB055ADFD73344A15ULL,
    0xA63D2E3059001187ULL, 0x751BF623F42E0DDEULL,
};

static const uint64_t AUTH_ODD[] = {
    0x3E22B34F502E7FDEULL, 0x24656B981875AB1CULL,
    0xA17F3456DF7BF8C3ULL, 0x6DF72E1941AEF698ULL,
    0x72226F011E66AB94ULL, 0x3831A3C606296B42ULL,
    0xFD7FF81881332C89ULL, 0x61A3F6474FF236C6ULL,
};

static const uint64_t AUTH_MASK = 0xA79A63F585D37BF0ULL;

// ── Authentication math ────────────────────────────────────────────

inline uint64_t SpeedEditorHID::rol8(uint64_t value) {
    return ((value << 56) | (value >> 8)) & 0xFFFFFFFFFFFFFFFFULL;
}

inline uint64_t SpeedEditorHID::rol8n(uint64_t value, int n) {
    for (int i = 0; i < n; i++) {
        value = rol8(value);
    }
    return value;
}

inline uint64_t SpeedEditorHID::calculateResponse(uint64_t challenge) {
    int n = challenge & 7;
    uint64_t v = rol8n(challenge, n);
    uint64_t k;

    if ((v & 1) == ((0x78 >> n) & 1)) {
        k = AUTH_EVEN[n];
    }
    else {
        v ^= rol8(v);
        k = AUTH_ODD[n];
    }

    return v ^ (rol8(v) & AUTH_MASK) ^ k;
}

// ── Constructor / Destructor ───────────────────────────────────────

inline bool SpeedEditorHID::authenticate() {
    if (!dev) { return false; }

    state = State::Authenticating;

    // Step 1 — request challenge
    uint8_t req[10] = {0x06, 0x00};
    sendFeatureReport(req, sizeof(req));

    uint8_t challengeBuf[10] = {};
    if (recvFeatureReport(0x06, challengeBuf, sizeof(challengeBuf)) < 0) {
        state = State::Disconnected;
        return false;
    }

    // Step 2 — acknowledge
    uint8_t ack[10] = {0x06, 0x01};
    sendFeatureReport(ack, sizeof(ack));

    uint8_t ackResp[10] = {};
    recvFeatureReport(0x06, ackResp, sizeof(ackResp));

    // Step 3 — compute and send response
    uint64_t challenge;
    memcpy(&challenge, &challengeBuf[2], sizeof(uint64_t));
    uint64_t response = calculateResponse(challenge);

    uint8_t respReport[10] = {0x06, 0x03};
    memcpy(&respReport[2], &response, sizeof(uint64_t));
    sendFeatureReport(respReport, sizeof(respReport));

    // Step 4 — verify acceptance
    uint8_t result[10] = {};
    if (recvFeatureReport(0x06, result, sizeof(result)) < 0) {
        state = State::Disconnected;
        return false;
    }

    if (result[0] != 0x06 || result[1] != 0x04) {
        state = State::Disconnected;
        return false;
    }

    state = State::Connected;
    return true;
}

// ── Post-auth init ─────────────────────────────────────────────────

} // namespace speededitor
