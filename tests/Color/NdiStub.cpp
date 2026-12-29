// Stands in for the library of the NDI runtime: what NdiDevice sends ends in a
// record the test reads back. Structures as in Processing.NDI.structs.h.
#include <atomic>
#include <cstdint>
#include <cstring>

#if defined(_WIN32)
#define STUB extern "C" __declspec(dllexport)
#else
#define STUB extern "C" __attribute__((visibility("default")))
#endif

struct Video {
    int xres, yres;
    std::uint32_t fourCc;
    int rateNum, rateDen;
    float aspect;
    int format;
    std::int64_t timecode;
    std::uint8_t* data;
    int stride;
    const char* metadata;
    std::int64_t timestamp;
};
struct Audio {
    int rate, channels, samples;
    std::int64_t timecode;
    std::uint32_t fourCc;
    std::uint8_t* data;
    int stride;
    const char* metadata;
    std::int64_t timestamp;
};
struct Record {
    std::atomic<int> alive{0}, videos{0}, samples{0};
    int width = 0, height = 0, stride = 0, rateNum = 0, rateDen = 0, channels = 0;
    std::uint32_t fourCc = 0;
    std::int64_t timecode = 0;
    std::uint16_t firstLuma = 0, firstCb = 0;
    float firstSample = 0.0F;
    char metadata[256] = {};
};
static Record record;

STUB bool NDIlib_initialize() { return true; }
STUB void NDIlib_destroy() {}
STUB void* NDIlib_send_create(const void*) {
    ++record.alive;
    return &record;
}
STUB void NDIlib_send_destroy(void*) { --record.alive; }
STUB void NDIlib_send_send_video_v2(void*, const Video* v) {
    record.width = v->xres;
    record.height = v->yres;
    record.stride = v->stride;
    record.rateNum = v->rateNum;
    record.rateDen = v->rateDen;
    record.fourCc = v->fourCc;
    record.timecode = v->timecode;
    std::memcpy(&record.firstLuma, v->data, 2);
    std::memcpy(&record.firstCb, v->data + static_cast<std::ptrdiff_t>(v->stride) * v->yres, 2);
    std::strncpy(record.metadata, v->metadata, sizeof(record.metadata) - 1);
    ++record.videos;
}
STUB void NDIlib_send_send_audio_v3(void*, const Audio* a) {
    record.channels = a->channels;
    std::memcpy(&record.firstSample, a->data, 4);
    record.samples += a->samples;
}
STUB int stubVideos() { return record.videos; }
STUB int stubSamples() { return record.samples; }
STUB int stubAlive() { return record.alive; }
STUB void stubPicture(int* numbers, std::int64_t* timecode, char* metadata) {
    const int all[] = {record.width, record.height, record.stride, record.rateNum, record.rateDen, record.channels, static_cast<int>(record.fourCc), record.firstLuma, record.firstCb};
    std::memcpy(numbers, all, sizeof(all));
    *timecode = record.timecode;
    std::memcpy(metadata, record.metadata, sizeof(record.metadata));
}
