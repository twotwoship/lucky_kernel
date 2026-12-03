#pragma once
#include "decodeddata.h"
#include <QByteArray>
#include <QVector>
#include <memory>
#include <optional>
#include <vector>

struct HistoryColumn { quint8 first=0, last=0, any=0, all=0xff; };
struct HistoryFile;
class WaveformHistoryWriter;
class DecodedHistoryWriter;

// Immutable after capture ends. The backing file is removed with its last owner.
class WaveformHistory {
public:
    quint64 sampleCount() const { return samples_; }
    quint64 transitionCount() const { return transitions_; }
    QVector<HistoryColumn> columns(quint64 first,quint64 count,int pixels,QString *error=nullptr) const;
private:
    friend class WaveformHistoryWriter;
    struct Block {
        quint64 firstSample=0;
        qint64 offset=0;
        quint32 bytes=0, count=0;
        quint8 first=0, last=0, any=0, all=0xff;
    };
    std::shared_ptr<HistoryFile> file_;
    QVector<Block> blocks_;
    quint64 samples_=0, transitions_=0;
};

class DecodedHistory {
public:
    quint64 eventCount() const { return events_; }
    QVector<DecodedEvent> events(quint64 first,quint64 end,qsizetype limit,bool *limited=nullptr,QString *error=nullptr) const;
    const std::optional<DecodedEvent> &latestValue() const { return latestValue_; }
private:
    friend class DecodedHistoryWriter;
    struct Block {
        quint64 minBegin=0, maxEnd=0, prefixMaxEnd=0, suffixMinBegin=0;
        qint64 offset=0;
        quint32 count=0;
    };
    std::shared_ptr<HistoryFile> file_;
    DecoderConfiguration config_;
    QVector<Block> blocks_;
    quint64 events_=0;
    std::optional<DecodedEvent> latestValue_;
};

struct CaptureHistory {
    std::shared_ptr<const WaveformHistory> waveform;
    std::vector<std::shared_ptr<const DecodedHistory>> decoders;
    quint64 sampleCount() const { return waveform?waveform->sampleCount():0; }
    quint64 eventCount() const;
    QVector<DecodedEvent> events(quint64 first,quint64 end,qsizetype limit,bool *limited=nullptr,QString *error=nullptr) const;
    std::optional<DecodedEvent> latestValue() const;
};
using CaptureHistoryPtr=std::shared_ptr<const CaptureHistory>;

// Each writer is created, used and closed on its recording thread.
class WaveformHistoryWriter {
public:
    WaveformHistoryWriter();
    ~WaveformHistoryWriter();
    bool append(const QByteArray &samples,quint64 firstSample);
    std::shared_ptr<const WaveformHistory> finish();
    QString errorString() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
class DecodedHistoryWriter {
public:
    explicit DecodedHistoryWriter(const DecoderConfiguration &config);
    ~DecodedHistoryWriter();
    bool append(const DecodedEvent &event);
    std::shared_ptr<const DecodedHistory> finish();
    QString errorString() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
