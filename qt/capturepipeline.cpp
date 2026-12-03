#include "capturepipeline.h"
#include "capturedecode.h"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace {
constexpr qsizetype PreviewBytes=32768;
constexpr qsizetype FrameBytes=1048576;
}

struct CaptureDecodePipeline::Impl {
    struct Frame { QByteArray samples; quint64 first=0; };
    struct Lane {
        DecoderConfiguration config;
        std::unique_ptr<DecodedHistoryWriter> recorder;
        std::shared_ptr<const DecodedHistory> recorded;
        CaptureDecodeSession decoder;
        std::thread thread;
        explicit Lane(const DecoderConfiguration &entry)
            : config(entry), decoder(DecodeSettings{{entry}},[this](const DecodedEvent &event) {
                if (recorder) recorder->append(event);
            }) {}
    };
    mutable std::mutex mutex;
    std::condition_variable ready;
    std::deque<Frame> frames;
    CaptureDecodeWindow published, finalWindow;
    unsigned pending=0;
    bool stopping=false, failed=false;
    std::chrono::milliseconds previewInterval;
    std::vector<std::unique_ptr<Lane>> lanes;
    std::mutex workMutex;
    std::condition_variable workReady, workDone;
    Frame active;
    quint64 activeRetain=0, generation=0;
    unsigned remaining=0;
    bool lanesStopping=false;
    QString laneError;
    std::thread thread;

    Impl(const DecodeSettings &settings,int previewMs) : previewInterval(std::max(1,previewMs)) {
        if (settings.configurations.size()>8) throw std::invalid_argument("at most eight decoder inputs");
        for (const auto &config:settings.configurations) lanes.push_back(std::make_unique<Lane>(config));
        try {
            for (auto &lane:lanes) lane->thread=std::thread([this,p=lane.get()] { runLane(*p); });
            thread=std::thread([this] { run(); });
        } catch (...) { stopLanes(); throw; }
    }
    ~Impl() { finish(); }
    void noteLaneError(const QString &error) {
        if (error.isEmpty()) return;
        std::lock_guard<std::mutex> lock(workMutex);
        if (laneError.isEmpty()) laneError=error;
    }
    void runLane(Lane &lane) noexcept {
        quint64 seen=0; QString initialError;
        try { lane.recorder=std::make_unique<DecodedHistoryWriter>(lane.config); }
        catch (const std::exception &e) { initialError=QString::fromUtf8(e.what()); }
        catch (...) { initialError=QStringLiteral("해석 기록 초기화 실패"); }
        for (;;) {
            Frame frame; quint64 retain;
            {
                std::unique_lock<std::mutex> lock(workMutex);
                workReady.wait(lock,[&] { return lanesStopping || generation!=seen; });
                if (lanesStopping) break;
                seen=generation; frame=active; retain=activeRetain;
            }
            QString error=initialError;
            try {
                if (error.isEmpty()) {
                    lane.decoder.feed(frame.samples,retain);
                    error=lane.recorder->errorString();
                }
            } catch (const std::exception &e) { error=QString::fromUtf8(e.what()); }
            catch (...) { error=QStringLiteral("unknown decoder failure"); }
            {
                std::lock_guard<std::mutex> lock(workMutex);
                if (!error.isEmpty() && laneError.isEmpty()) laneError=error;
                if (--remaining==0) workDone.notify_one();
            }
        }
        // Finish protocol state and close the event log on the owning lane.
        try { if (initialError.isEmpty()) lane.decoder.finish(); }
        catch (const std::exception &e) { noteLaneError(QString::fromUtf8(e.what())); }
        catch (...) { noteLaneError(QStringLiteral("디코딩 마무리 실패")); }
        try {
            if (lane.recorder) {
                lane.recorded=lane.recorder->finish(); noteLaneError(lane.recorder->errorString());
            } else noteLaneError(initialError);
        } catch (const std::exception &e) { noteLaneError(QString::fromUtf8(e.what())); }
        catch (...) { noteLaneError(QStringLiteral("해석 기록 마무리 실패")); }
        lane.recorder.reset();
    }
    void decode(const Frame &frame,quint64 retain) {
        if (lanes.empty()) return;
        std::unique_lock<std::mutex> lock(workMutex);
        active=frame; activeRetain=retain; remaining=unsigned(lanes.size()); ++generation;
        workReady.notify_all();
        workDone.wait(lock,[this] { return remaining==0; });
        active.samples.clear();
        if (!laneError.isEmpty()) throw std::runtime_error(laneError.toStdString());
    }
    QVector<DecodedEvent> events(quint64 first,quint64 end) const {
        QVector<DecodedEvent> result;
        for (const auto &lane:lanes) result+=lane->decoder.events(first,end);
        std::stable_sort(result.begin(),result.end(),[](const auto &a,const auto &b) { return a.event.begin<b.event.begin; });
        return result;
    }
    quint64 droppedEvents() const {
        quint64 total=0; for (const auto &lane:lanes) total+=lane->decoder.droppedEvents(); return total;
    }
    void stopLanes() {
        {
            std::lock_guard<std::mutex> lock(workMutex); lanesStopping=true;
        }
        workReady.notify_all();
        for (auto &lane:lanes) if (lane->thread.joinable()) lane->thread.join();
    }
    void run() noexcept {
        quint64 end=0;
        auto nextPreview=std::chrono::steady_clock::now();
        std::unique_ptr<WaveformHistoryWriter> waveform;
        try {
            waveform=std::make_unique<WaveformHistoryWriter>();
            for (;;) {
                Frame frame;
                {
                    std::unique_lock<std::mutex> lock(mutex);
                    ready.wait(lock,[this] { return stopping || !frames.empty(); });
                    if (frames.empty()) break;
                    frame=std::move(frames.front()); frames.pop_front();
                }
                if (frame.first!=end) throw std::runtime_error("non-contiguous decoder input");
                if (!waveform->append(frame.samples,frame.first))
                    throw std::runtime_error(waveform->errorString().toStdString());
                end=frame.first+quint64(frame.samples.size());
                decode(frame,end>quint64(PreviewBytes)?end-quint64(PreviewBytes):0);
                const auto now=std::chrono::steady_clock::now();
                const bool publish=now>=nextPreview;
                CaptureDecodeWindow window;
                if (publish) {
                    window.samples=frame.samples.right(PreviewBytes);
                    window.firstSample=end-quint64(window.samples.size()); window.endSample=end;
                    window.decoded=events(window.firstSample,end); window.droppedEvents=droppedEvents();
                    nextPreview=now+previewInterval;
                }
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    --pending; if (publish) published=std::move(window);
                }
            }
        } catch (const std::exception &e) { fail(QString::fromUtf8(e.what())); }
        catch (...) { fail(QStringLiteral("unknown recording failure")); }
        stopLanes();
        try {
            auto history=std::make_shared<CaptureHistory>();
            if (waveform) {
                history->waveform=waveform->finish();
                if (!waveform->errorString().isEmpty()) fail(waveform->errorString());
            }
            for (const auto &lane:lanes) if (lane->recorded) history->decoders.push_back(lane->recorded);
            if (!laneError.isEmpty()) fail(laneError);
            std::lock_guard<std::mutex> lock(mutex);
            finalWindow.firstSample=0; finalWindow.endSample=history->sampleCount();
            finalWindow.history=std::move(history); finalWindow.error=published.error;
        } catch (const std::exception &e) { fail(QString::fromUtf8(e.what())); }
        catch (...) { fail(QStringLiteral("수집 기록 마무리 실패")); }
    }
    void fail(const QString &message) {
        std::lock_guard<std::mutex> lock(mutex);
        failed=true; frames.clear(); pending=0;
        if (published.error.isEmpty()) published.error=message;
        finalWindow.error=published.error;
    }
    CaptureDecodeWindow finish() {
        {
            std::lock_guard<std::mutex> lock(mutex); stopping=true;
        }
        ready.notify_one();
        if (thread.joinable()) thread.join();
        std::lock_guard<std::mutex> lock(mutex);
        return finalWindow;
    }
};

CaptureDecodePipeline::CaptureDecodePipeline(const DecodeSettings &settings,int previewMs)
    : impl_(std::make_unique<Impl>(settings,previewMs)) {}
CaptureDecodePipeline::~CaptureDecodePipeline()=default;
CaptureDecodePipeline::SubmitResult CaptureDecodePipeline::submit(const QByteArray &samples,quint64 firstSample) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->failed || impl_->stopping || samples.size()!=FrameBytes) return SubmitResult::Failed;
    if (impl_->pending>=MaxPendingFrames) return SubmitResult::Full;
    impl_->frames.push_back({samples,firstSample}); ++impl_->pending;
    impl_->ready.notify_one(); return SubmitResult::Accepted;
}
CaptureDecodeWindow CaptureDecodePipeline::progress() const {
    std::lock_guard<std::mutex> lock(impl_->mutex); return impl_->published;
}
CaptureDecodeWindow CaptureDecodePipeline::finish() { return impl_->finish(); }
