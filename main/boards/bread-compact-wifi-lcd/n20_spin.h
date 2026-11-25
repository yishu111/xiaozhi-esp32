#pragma once

#include <stdint.h>
#include <string.h>

// Two TB6612 channels and one SC09 pan servo. Default output is off.
// A start is time-bounded even if the caller disappears.
// Wheels and the servo never run together. There is no encoder or
// servo feedback, so this cannot detect a mechanical stall.

namespace n20 {

constexpr int kMaxDutyPercent = 30;
constexpr int kMaxRunMs = 800;
constexpr int kRampMs = 200;
constexpr int kTickMs = 50;
constexpr int kPwmHz = 20000;

enum class LineAction {
    kNone,
    kStart,  // Channel A, same as "motor left". Kept for the existing test command.
    kLeft,
    kRight,
    kBoth,
    kStop,
    kHeadLeft,
    kHeadRight,
    kHeadCenter,
    kHeadStop,
    kReject,
};

inline LineAction ParseLine(const char* line) {
    if (line == nullptr) {
        return LineAction::kReject;
    }
    if (line[0] == '\0') {
        return LineAction::kNone;
    }
    if (strcmp(line, "motor start") == 0 || strcmp(line, "motor left") == 0) {
        return strcmp(line, "motor start") == 0 ? LineAction::kStart : LineAction::kLeft;
    }
    if (strcmp(line, "motor right") == 0) {
        return LineAction::kRight;
    }
    if (strcmp(line, "motor both") == 0) {
        return LineAction::kBoth;
    }
    if (strcmp(line, "motor stop") == 0) {
        return LineAction::kStop;
    }
    if (strcmp(line, "head left") == 0) {
        return LineAction::kHeadLeft;
    }
    if (strcmp(line, "head right") == 0) {
        return LineAction::kHeadRight;
    }
    if (strcmp(line, "head center") == 0) {
        return LineAction::kHeadCenter;
    }
    if (strcmp(line, "head stop") == 0) {
        return LineAction::kHeadStop;
    }
    return LineAction::kReject;
}

// Assembles one console line. Only '\n' or '\r' completes a command.
// Overflow or a non-printable byte rejects the whole line.
class LineBuffer {
public:
    static constexpr int kCap = 32;

    bool Push(unsigned char ch, LineAction* action) {
        if (ch == '\n' || ch == '\r') {
            bool reject = overflow_ || binary_;
            overflow_ = false;
            binary_ = false;
            buf_[len_] = '\0';
            len_ = 0;
            *action = reject ? LineAction::kReject : ParseLine(buf_);
            return true;
        }
        if (len_ >= kCap - 1) {
            overflow_ = true;
            return false;
        }
        if (ch < 0x20 || ch > 0x7e) {
            binary_ = true;
        }
        buf_[len_++] = static_cast<char>(ch);
        return false;
    }

private:
    char buf_[kCap] = {};
    int len_ = 0;
    bool overflow_ = false;
    bool binary_ = false;
};

// Feetech SCSCL (Waveshare SC09). The Waveshare sample and this repo's
// stackchan driver both open the bus at 1000000 8N1. Speed 0 means maximum;
// 200 steps/s finishes a 64-count nudge inside the 800 ms torque window.
constexpr int kServoBaud = 1000000;
constexpr uint8_t kServoId = 1;
constexpr uint8_t kTorqueAddr = 40;
constexpr uint8_t kGoalPosAddr = 42;
constexpr int kServoCenter = 511;
constexpr int kServoNudge = 64;
constexpr int kServoSpeed = 200;

struct Output {
    bool stby = false;
    bool ain1 = false;
    bool ain2 = false;
    bool bin1 = false;
    bool bin2 = false;
    int duty_percent = 0;
    bool head = false;
    int head_position = kServoCenter;
};

inline Output Sanitize(Output in) {
    if (in.head) {
        // A head move must not also drive the bridge.
        if (in.stby || in.duty_percent != 0 || in.ain1 || in.ain2 || in.bin1 || in.bin2 ||
            in.head_position < 0 || in.head_position > 1023) {
            return Output{};
        }
        Output out;
        out.head = true;
        out.head_position = in.head_position;
        return out;
    }
    if (in.duty_percent < 0) {
        in.duty_percent = 0;
    }
    if (in.duty_percent > kMaxDutyPercent) {
        in.duty_percent = kMaxDutyPercent;
    }
    const bool left = in.ain1 && !in.ain2;
    const bool right = in.bin1 && !in.bin2;
    if (!in.stby || in.duty_percent == 0 || in.ain2 || in.bin2 || (!left && !right)) {
        return Output{};
    }
    Output out;
    out.stby = true;
    out.ain1 = left;
    out.bin1 = right;
    out.duty_percent = in.duty_percent;
    return out;
}

struct Packet {
    uint8_t bytes[16]{};
    int len = 0;
};

inline Packet ServoWrite(uint8_t addr, const uint8_t* data, int n) {
    Packet packet;
    packet.bytes[0] = 0xFF;
    packet.bytes[1] = 0xFF;
    packet.bytes[2] = kServoId;
    packet.bytes[3] = static_cast<uint8_t>(n + 3);
    packet.bytes[4] = 0x03;
    packet.bytes[5] = addr;
    for (int i = 0; i < n; ++i) {
        packet.bytes[6 + i] = data[i];
    }
    const int checksum_at = 6 + n;
    int sum = 0;
    for (int i = 2; i < checksum_at; ++i) {
        sum += packet.bytes[i];
    }
    packet.bytes[checksum_at] = static_cast<uint8_t>(~sum);
    packet.len = checksum_at + 1;
    return packet;
}

inline Packet TorquePacket(bool on) {
    const uint8_t enable = on ? 1 : 0;
    return ServoWrite(kTorqueAddr, &enable, 1);
}

inline Packet MovePacket(int position) {
    if (position < 0) {
        position = 0;
    }
    if (position > 1023) {
        position = 1023;
    }
    // SCSCL puts the high byte at the lower address. Little-endian words
    // make this servo run to the mechanical end (see stackchan/feetech_scs.cc).
    const uint8_t data[6] = {
        static_cast<uint8_t>((position >> 8) & 0xFF),
        static_cast<uint8_t>(position & 0xFF),
        0,
        0,
        static_cast<uint8_t>((kServoSpeed >> 8) & 0xFF),
        static_cast<uint8_t>(kServoSpeed & 0xFF),
    };
    return ServoWrite(kGoalPosAddr, data, 6);
}

enum class CommandResult {
    kIgnored,
    kStarted,
    kBusy,
    kStopped,
    kRejected,
};

class SpinPolicy {
public:
    Output OutputNow(int64_t now_ms) {
        LatchTimeout(now_ms);
        return output_;
    }

    bool ConsumeTimeout() {
        bool timed_out = timed_out_;
        timed_out_ = false;
        return timed_out;
    }

    bool running() const { return wheels_ || head_; }

    bool wheels() const { return wheels_; }

    bool head() const { return head_; }

    int64_t DeadlineMs() const { return running() ? start_ms_ + kMaxRunMs : 0; }

    // Hardware one-shot. Already-stopped is not a new timeout.
    void NoteDeadline() {
        if (!running()) {
            return;
        }
        ForceOff();
        timed_out_ = true;
    }

    CommandResult Apply(LineAction action, int64_t now_ms) {
        const bool was_wheels = wheels_;
        const bool was_head = head_;
        LatchTimeout(now_ms);
        if (action == LineAction::kNone) {
            return CommandResult::kIgnored;
        }
        if (action == LineAction::kReject) {
            return CommandResult::kRejected;
        }
        if (action == LineAction::kStop) {
            if (was_wheels) {
                StopWheels();
                if (!head_) {
                    timed_out_ = false;
                }
            }
            return CommandResult::kStopped;
        }
        if (action == LineAction::kHeadStop) {
            if (was_head) {
                StopHead();
                if (!wheels_) {
                    timed_out_ = false;
                }
            }
            return CommandResult::kStopped;
        }
        const bool want_head = action == LineAction::kHeadLeft ||
                               action == LineAction::kHeadRight ||
                               action == LineAction::kHeadCenter;
        if (want_head) {
            if (wheels_) {
                return CommandResult::kRejected;
            }
            if (head_) {
                return CommandResult::kBusy;
            }
            head_ = true;
            wheels_ = false;
            which_ = action;
            start_ms_ = now_ms;
            timed_out_ = false;
            ApplyHead();
            return CommandResult::kStarted;
        }
        if (head_) {
            return CommandResult::kRejected;
        }
        if (wheels_) {
            return CommandResult::kBusy;
        }
        wheels_ = true;
        which_ = action;
        start_ms_ = now_ms;
        timed_out_ = false;
        ApplyDrive(now_ms);
        return CommandResult::kStarted;
    }

private:
    void ForceOff() {
        wheels_ = false;
        head_ = false;
        output_ = Output{};
    }

    void StopWheels() {
        if (!wheels_) {
            return;
        }
        wheels_ = false;
        if (!head_) {
            output_ = Output{};
        }
        timed_out_ = false;
    }

    void StopHead() {
        if (!head_) {
            return;
        }
        head_ = false;
        if (!wheels_) {
            output_ = Output{};
        }
        timed_out_ = false;
    }

    void LatchTimeout(int64_t now_ms) {
        if (!running()) {
            return;
        }
        if (now_ms < start_ms_ || now_ms - start_ms_ >= kMaxRunMs) {
            ForceOff();
            timed_out_ = true;
            return;
        }
        if (head_) {
            ApplyHead();
        } else {
            ApplyDrive(now_ms);
        }
    }

    void ApplyHead() {
        int position = kServoCenter;
        if (which_ == LineAction::kHeadLeft) {
            position = kServoCenter - kServoNudge;
        } else if (which_ == LineAction::kHeadRight) {
            position = kServoCenter + kServoNudge;
        }
        output_ = Output{};
        output_.head = true;
        output_.head_position = position;
    }

    void ApplyDrive(int64_t now_ms) {
        int elapsed = static_cast<int>(now_ms - start_ms_);
        if (elapsed < 0) {
            elapsed = kMaxRunMs;
        }
        int duty = kMaxDutyPercent;
        if (elapsed < kRampMs) {
            duty = kMaxDutyPercent * elapsed / kRampMs;
        }
        if (duty > kMaxDutyPercent) {
            duty = kMaxDutyPercent;
        }
        if (duty < 0) {
            duty = 0;
        }
        const bool left = which_ == LineAction::kStart || which_ == LineAction::kLeft ||
                          which_ == LineAction::kBoth;
        const bool right = which_ == LineAction::kRight || which_ == LineAction::kBoth;
        output_ = Output{};
        output_.stby = duty > 0;
        output_.ain1 = left && duty > 0;
        output_.bin1 = right && duty > 0;
        output_.duty_percent = duty;
    }

    bool wheels_ = false;
    bool head_ = false;
    bool timed_out_ = false;
    LineAction which_ = LineAction::kNone;
    int64_t start_ms_ = 0;
    Output output_{};
};

}  // namespace n20

void InitializeN20Spin();
