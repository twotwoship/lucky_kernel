#pragma once
#include "capturehistory.h"
#include <QByteArray>
#include <memory>

struct CaptureDecodeWindow {
    QByteArray samples;
    quint64 firstSample=0, endSample=0, droppedEvents=0;
    QVector<DecodedEvent> decoded;
    QString error;
    CaptureHistoryPtr history;
};

// Bounded, ordered handoff from the socket worker to a dedicated decoder.
// Frames are implicitly shared; no raw frame is posted to the GUI thread.
class CaptureDecodePipeline {
public:
    static constexpr unsigned MaxPendingFrames=16;
    enum class SubmitResult { Accepted, Full, Failed };
    explicit CaptureDecodePipeline(const DecodeSettings &settings, int previewMs=250);
    ~CaptureDecodePipeline();
    CaptureDecodePipeline(const CaptureDecodePipeline &)=delete;
    CaptureDecodePipeline &operator=(const CaptureDecodePipeline &)=delete;
    SubmitResult submit(const QByteArray &samples, quint64 firstSample);
    CaptureDecodeWindow progress() const;
    // Drain every accepted frame and finish protocol state after STOP_ACK.
    // The result owns the entire waveform/event history, with no raw frame archive.
    CaptureDecodeWindow finish();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
