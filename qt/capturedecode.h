#pragma once
#include "decodeddata.h"
#include <QByteArray>
#include <deque>
#include <memory>
#include <functional>
#include <vector>

// Used by one decoder task at a time. Accepted samples stay contiguous.
class CaptureDecodeSession {
public:
    static constexpr size_t EventsPerDecoder=4096;
    using Recorder=std::function<void(const DecodedEvent &)>;
    explicit CaptureDecodeSession(const DecodeSettings &settings, Recorder recorder={});
    ~CaptureDecodeSession();
    void feed(const QByteArray &samples, quint64 retainFrom);
    void finish();
    QVector<DecodedEvent> events(quint64 first, quint64 end) const;
    quint64 droppedEvents() const { return dropped_; }
private:
    struct Slot;
    std::vector<std::unique_ptr<Slot>> slots_;
    Recorder recorder_;
    quint64 dropped_=0, retainFrom_=0;
    void trim();
};
