#include "capturehistory.h"
#include <QDir>
#include <QFile>
#include <QTemporaryFile>
#include <QtEndian>
#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

struct HistoryFile {
    QString path;
    ~HistoryFile() { if (!path.isEmpty()) QFile::remove(path); }
};
namespace {
constexpr quint32 WaveBlockRecords=2048, EventBlockRecords=1024;
constexpr qsizetype EventBytes=27;
std::shared_ptr<HistoryFile> openHistory(QTemporaryFile &file) {
    if (!file.open()) throw std::runtime_error((QStringLiteral("기록 파일 생성 실패: ")+file.errorString()).toStdString());
    auto result=std::make_shared<HistoryFile>(); result->path=file.fileName();
    file.setAutoRemove(false);
    return result;
}
void putVarint(QByteArray &out,quint64 value) {
    while (value>=128) { out.append(char((value&127)|128)); value>>=7; }
    out.append(char(value));
}
bool getVarint(const QByteArray &data,qsizetype &at,quint64 &value) {
    value=0;
    for (unsigned shift=0;shift<64;shift+=7) {
        if (at>=data.size()) return false;
        const auto byte=quint8(data[at++]);
        if (shift==63 && (byte&0xfe)) return false;
        value|=quint64(byte&127)<<shift;
        if (!(byte&128)) return true;
    }
    return false;
}
bool readBlock(QFile &file,qint64 offset,qint64 bytes,QByteArray &data,QString *error) {
    if (!file.seek(offset)) { if (error) *error=file.errorString(); return false; }
    data=file.read(bytes);
    if (data.size()!=bytes) {
        if (error) *error=QStringLiteral("기록 파일을 끝까지 읽지 못했습니다.");
        return false;
    }
    return true;
}
}

struct WaveformHistoryWriter::Impl {
    QTemporaryFile file{QDir::tempPath()+QStringLiteral("/LuckyKernel-wave-XXXXXX")};
    std::shared_ptr<WaveformHistory> history=std::make_shared<WaveformHistory>();
    QByteArray pending;
    WaveformHistory::Block block;
    quint64 previousSample=0;
    quint8 previousValue=0;
    bool haveValue=false, finished=false;
    QString error;
    Impl() { history->file_=openHistory(file); pending.reserve(16384); }
    ~Impl() { file.close(); }
    bool flush() {
        if (!block.count) return error.isEmpty();
        block.offset=file.pos(); block.bytes=quint32(pending.size());
        if (file.write(pending)!=pending.size()) {
            error=QStringLiteral("파형 기록 저장 실패: ")+file.errorString();
            history->samples_=std::min(history->samples_,block.firstSample);
            return false;
        }
        history->blocks_.append(block); history->transitions_+=block.count;
        pending.clear(); block={}; return true;
    }
    bool transition(quint64 sample,quint8 value) {
        if (!block.count) { block.firstSample=sample; block.first=value; previousSample=sample; }
        putVarint(pending,sample-previousSample); pending.append(char(value));
        previousSample=sample; block.last=value; block.any|=value; block.all&=value; ++block.count;
        return block.count<WaveBlockRecords || flush();
    }
};
WaveformHistoryWriter::WaveformHistoryWriter() : impl_(std::make_unique<Impl>()) {}
WaveformHistoryWriter::~WaveformHistoryWriter()=default;
bool WaveformHistoryWriter::append(const QByteArray &samples,quint64 firstSample) {
    auto &s=*impl_;
    if (s.finished || !s.error.isEmpty()) return false;
    if (firstSample!=s.history->samples_ || quint64(samples.size())>std::numeric_limits<quint64>::max()-firstSample) {
        s.error=QStringLiteral("파형 기록의 샘플 순서가 연속되지 않습니다."); return false;
    }
    const auto *data=reinterpret_cast<const quint8 *>(samples.constData());
    for (qsizetype i=0;i<samples.size();++i) {
        if (!s.haveValue || data[i]!=s.previousValue) {
            if (!s.transition(firstSample+quint64(i),data[i])) return false;
            s.haveValue=true; s.previousValue=data[i];
        }
    }
    s.history->samples_=firstSample+quint64(samples.size()); return true;
}
std::shared_ptr<const WaveformHistory> WaveformHistoryWriter::finish() {
    auto &s=*impl_;
    if (!s.finished) {
        if (s.error.isEmpty()) s.flush();
        if (!s.file.flush() && s.error.isEmpty()) s.error=QStringLiteral("파형 기록 마무리 실패: ")+s.file.errorString();
        s.file.close(); s.finished=true;
    }
    return s.history;
}
QString WaveformHistoryWriter::errorString() const { return impl_->error; }

QVector<HistoryColumn> WaveformHistory::columns(quint64 first,quint64 count,int pixels,QString *error) const {
    QVector<HistoryColumn> result;
    if (error) error->clear();
    if (!count || first>=samples_ || pixels<=0 || blocks_.isEmpty()) return result;
    count=std::min(count,samples_-first);
    QFile file(file_->path);
    if (!file.open(QIODevice::ReadOnly)) { if (error) *error=file.errorString(); return result; }
    struct Transition { quint64 sample; quint8 value; };
    QVector<Transition> cache;
    qsizetype cached=-1;
    auto load=[&](qsizetype index) {
        if (index==cached) return true;
        const auto &block=blocks_[index]; QByteArray bytes;
        if (!readBlock(file,block.offset,block.bytes,bytes,error)) return false;
        cache.clear(); cache.reserve(block.count);
        qsizetype at=0; quint64 sample=block.firstSample;
        for (quint32 i=0;i<block.count;++i) {
            quint64 delta;
            if (!getVarint(bytes,at,delta) || at>=bytes.size() || (!i && delta) || (i && !delta)
                || delta>std::numeric_limits<quint64>::max()-sample) {
                if (error) *error=QStringLiteral("파형 기록 형식 오류"); return false;
            }
            sample+=delta; cache.append({sample,quint8(bytes[at++])});
        }
        if (at!=bytes.size()) { if (error) *error=QStringLiteral("파형 기록 길이 오류"); return false; }
        cached=index; return true;
    };
    result.reserve(pixels);
    for (int x=0;x<pixels;++x) {
        const quint64 begin=first+std::min(count-1,quint64(static_cast<long double>(count)*x/pixels));
        const quint64 end=std::min(first+count,std::max(begin+1,first+quint64(static_cast<long double>(count)*(x+1)/pixels)));
        auto found=std::upper_bound(blocks_.begin(),blocks_.end(),begin,[](quint64 key,const Block &b) { return key<b.firstSample; });
        qsizetype index=std::max<qsizetype>(0,found-blocks_.begin()-1);
        HistoryColumn column; bool haveFirst=false;
        while (index<blocks_.size() && blocks_[index].firstSample<end) {
            const auto &block=blocks_[index];
            const quint64 blockEnd=index+1<blocks_.size()?blocks_[index+1].firstSample:samples_;
            const quint64 lo=std::max(begin,block.firstSample), hi=std::min(end,blockEnd);
            if (lo>=hi) { ++index; continue; }
            quint8 a,b,any,all;
            if (lo==block.firstSample && hi==blockEnd) {
                a=block.first; b=block.last; any=block.any; all=block.all;
            } else {
                if (!load(index)) return {};
                auto value=std::upper_bound(cache.begin(),cache.end(),lo,[](quint64 key,const Transition &t) { return key<t.sample; });
                if (value==cache.begin()) { if (error) *error=QStringLiteral("파형 초기 상태 누락"); return {}; }
                --value; a=b=any=all=value->value; ++value;
                for (;value!=cache.end() && value->sample<hi;++value) {
                    b=value->value; any|=b; all&=b;
                }
            }
            if (!haveFirst) { column.first=a; haveFirst=true; }
            column.last=b; column.any|=any; column.all&=all; ++index;
        }
        result.append(column);
    }
    return result;
}

struct DecodedHistoryWriter::Impl {
    QTemporaryFile file{QDir::tempPath()+QStringLiteral("/LuckyKernel-decode-XXXXXX")};
    std::shared_ptr<DecodedHistory> history=std::make_shared<DecodedHistory>();
    QByteArray pending;
    DecodedHistory::Block block;
    std::optional<DecodedEvent> pendingLatest;
    bool finished=false;
    QString error;
    explicit Impl(const DecoderConfiguration &config) {
        history->config_=config; history->file_=openHistory(file); pending.reserve(EventBytes*EventBlockRecords);
    }
    ~Impl() { file.close(); }
    bool flush() {
        if (!block.count) return error.isEmpty();
        block.offset=file.pos();
        if (file.write(pending)!=pending.size()) { error=QStringLiteral("해석 기록 저장 실패: ")+file.errorString(); return false; }
        block.prefixMaxEnd=std::max(block.maxEnd,history->blocks_.isEmpty()?quint64(0):history->blocks_.back().prefixMaxEnd);
        history->blocks_.append(block); history->events_+=block.count;
        if (pendingLatest) history->latestValue_=std::move(pendingLatest);
        pendingLatest.reset();
        pending.clear(); block={}; return true;
    }
};
DecodedHistoryWriter::DecodedHistoryWriter(const DecoderConfiguration &config) : impl_(std::make_unique<Impl>(config)) {}
DecodedHistoryWriter::~DecodedHistoryWriter()=default;
bool DecodedHistoryWriter::append(const DecodedEvent &decoded) {
    auto &s=*impl_; const auto &e=decoded.event;
    if (s.finished || !s.error.isEmpty()) return false;
    char bytes[EventBytes];
    qToLittleEndian<quint64>(e.begin,bytes); qToLittleEndian<quint64>(e.end,bytes+8);
    qToLittleEndian<quint32>(e.value,bytes+16);
    bytes[20]=char(e.bits); bytes[21]=char(e.channel); bytes[22]=char(e.protocol); bytes[23]=char(e.kind);
    bytes[24]=char(e.error); bytes[25]=char(e.read); bytes[26]=decoded.direction=="MOSI"?1:decoded.direction=="MISO"?2:0;
    s.pending.append(bytes,EventBytes);
    s.block.minBegin=s.block.count?std::min(s.block.minBegin,e.begin):e.begin;
    s.block.maxEnd=std::max(s.block.maxEnd,e.end); ++s.block.count;
    if (e.kind==logic::Kind::Data || e.kind==logic::Kind::Address) s.pendingLatest=decoded;
    return s.block.count<EventBlockRecords || s.flush();
}
std::shared_ptr<const DecodedHistory> DecodedHistoryWriter::finish() {
    auto &s=*impl_;
    if (!s.finished) {
        if (s.error.isEmpty()) s.flush();
        if (!s.file.flush() && s.error.isEmpty()) s.error=QStringLiteral("해석 기록 마무리 실패: ")+s.file.errorString();
        s.file.close(); s.finished=true;
        quint64 suffix=std::numeric_limits<quint64>::max();
        for (qsizetype i=s.history->blocks_.size();i>0;--i) {
            auto &block=s.history->blocks_[i-1]; suffix=std::min(suffix,block.minBegin); block.suffixMinBegin=suffix;
        }
    }
    return s.history;
}
QString DecodedHistoryWriter::errorString() const { return impl_->error; }

QVector<DecodedEvent> DecodedHistory::events(quint64 first,quint64 end,qsizetype limit,bool *limited,QString *error) const {
    QVector<DecodedEvent> result;
    if (limited) *limited=false;
    if (error) error->clear();
    if (first>=end || limit<=0 || blocks_.isEmpty()) return result;
    QFile file(file_->path);
    if (!file.open(QIODevice::ReadOnly)) { if (error) *error=file.errorString(); return result; }
    auto block=std::upper_bound(blocks_.begin(),blocks_.end(),first,[](quint64 key,const Block &b) { return key<b.prefixMaxEnd; });
    for (;block!=blocks_.end() && block->suffixMinBegin<end;++block) {
        if (block->maxEnd<=first || block->minBegin>=end) continue;
        QByteArray bytes;
        if (!readBlock(file,block->offset,qint64(block->count)*EventBytes,bytes,error)) return {};
        for (quint32 i=0;i<block->count;++i) {
            const char *p=bytes.constData()+qsizetype(i)*EventBytes;
            const quint64 begin=qFromLittleEndian<quint64>(p), finish=qFromLittleEndian<quint64>(p+8);
            if (finish<=first || begin>=end) continue;
            if (result.size()>=limit) { if (limited) *limited=true; return result; }
            logic::Event event{logic::Protocol(quint8(p[22])),logic::Kind(quint8(p[23])),begin,finish,
                qFromLittleEndian<quint32>(p+16),quint8(p[20]),qint8(p[21]),logic::Error(quint8(p[24])),bool(p[25])};
            const QString direction=p[26]==1?QStringLiteral("MOSI"):p[26]==2?QStringLiteral("MISO"):config_.direction;
            result.append({event,config_.groupId,config_.groupName,direction});
        }
    }
    return result;
}
quint64 CaptureHistory::eventCount() const {
    quint64 total=0; for (const auto &decoder:decoders) if (decoder) total+=decoder->eventCount(); return total;
}
QVector<DecodedEvent> CaptureHistory::events(quint64 first,quint64 end,qsizetype limit,bool *limited,QString *error) const {
    QVector<DecodedEvent> result; bool anyLimited=false;
    if (limited) *limited=false;
    if (error) error->clear();
    if (first>=end || limit<=0) return result;
    for (const auto &decoder:decoders) if (decoder) {
        bool laneLimited=false; QString laneError;
        result+=decoder->events(first,end,limit,&laneLimited,&laneError);
        anyLimited|=laneLimited;
        if (!laneError.isEmpty()) { if (error) *error=laneError; return {}; }
    }
    std::stable_sort(result.begin(),result.end(),[](const auto &a,const auto &b) { return a.event.begin<b.event.begin; });
    if (result.size()>limit) { result.resize(limit); anyLimited=true; }
    if (limited) *limited=anyLimited;
    return result;
}
std::optional<DecodedEvent> CaptureHistory::latestValue() const {
    std::optional<DecodedEvent> result;
    for (const auto &decoder:decoders) if (decoder && decoder->latestValue()) {
        const auto &value=*decoder->latestValue();
        if (value.event.begin>=sampleCount()) continue;
        if (!result || value.event.begin>result->event.begin) result=value;
    }
    return result;
}
