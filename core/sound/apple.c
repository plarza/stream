// AAC, ALAC and Opus, by the system's own decoders: a packet in, its frames out.
#include <AudioToolbox/AudioToolbox.h>
#include <stdlib.h>

#include "inside.h"

enum { FRAMES_MOST = 1 << 13, MORE = 'more', OPUS_MOST = 5760 };

typedef struct {
  Codec codec;
  CodecKind kind;
  AudioConverterRef converter;
  const Packet *packet;
  AudioStreamPacketDescription about;
  bool given;
  float *out;
  float *sorted;
  size_t room;  // frames
} Apple;

// Hands over the one packet there is. The second time it's asked, it says that more comes later: without a
// packet and without that, the converter would think the song was over.
static OSStatus give(AudioConverterRef converter, UInt32 *count, AudioBufferList *data, AudioStreamPacketDescription **about, void *context) {
  (void)converter;
  Apple *apple = context;
  if (apple->given) {
    *count = 0;
    return MORE;
  }
  apple->given = true;
  *count = 1;
  data->mNumberBuffers = 1;
  data->mBuffers[0].mNumberChannels = apple->codec.channels;
  data->mBuffers[0].mData = (void *)apple->packet->data.at;
  data->mBuffers[0].mDataByteSize = (UInt32)apple->packet->data.length;
  apple->about = (AudioStreamPacketDescription){.mDataByteSize = (UInt32)apple->packet->data.length};
  if (about) *about = &apple->about;
  return noErr;
}

static void apple_reset(Codec *codec) {
  AudioConverterReset(((Apple *)codec)->converter);
}

// From the order MPEG has channels in, with the centre first, to that of FLAC and WAV.
static const uint8_t *order_of(const Apple *apple) {
  static const uint8_t ORDERS[9][8] = {[3] = {1, 2, 0}, [4] = {1, 2, 0, 3}, [5] = {1, 2, 0, 3, 4}, [6] = {1, 2, 0, 5, 3, 4}, [7] = {1, 2, 0, 6, 3, 4, 5}, [8] = {3, 4, 0, 7, 5, 6, 1, 2}};
  bool other = apple->kind != CODEC_OPUS && apple->codec.channels >= 3 && apple->codec.channels <= 8;
  return other ? ORDERS[apple->codec.channels] : NULL;
}

static void sort(Apple *apple, const uint8_t *order, size_t frames) {
  uint32_t channels = apple->codec.channels;
  for (size_t i = 0; i < frames; i++) {
    for (uint32_t c = 0; c < channels; c++) apple->sorted[i * channels + c] = apple->out[i * channels + order[c]];
  }
}

static bool apple_decode(Codec *codec, const Packet *packet, const float **samples, size_t *frames) {
  Apple *apple = (Apple *)codec;
  if (packet->data.length == 0) return false;
  apple->packet = packet;
  apple->given = false;
  size_t have = 0;
  uint32_t channels = codec->channels;
  for (;;) {
    UInt32 count = (UInt32)(apple->room - have);
    AudioBufferList list = {1, {{channels, count * channels * (UInt32)sizeof(float), apple->out + have * channels}}};
    OSStatus status = AudioConverterFillComplexBuffer(apple->converter, give, apple, &count, &list, NULL);
    have += count;
    if (status == MORE || (status == noErr && count == 0)) break;
    if (status != noErr) {
      apple_reset(codec);
      return false;
    }
    if (have == apple->room) {
      apple->room *= 2;
      apple->out = aza_grow(apple->out, aza_times(apple->room, channels * sizeof(float)));
      apple->sorted = aza_grow(apple->sorted, aza_times(apple->room, channels * sizeof(float)));
    }
  }
  const uint8_t *order = order_of(apple);
  if (order) sort(apple, order, have);
  *samples = order ? apple->sorted : apple->out;
  *frames = have;
  return true;
}

static void apple_close(Codec *codec) {
  Apple *apple = (Apple *)codec;
  if (apple->converter) AudioConverterDispose(apple->converter);
  free(apple->out);
  free(apple->sorted);
  free(apple);
}

// AAC's header as the system wants it: inside the descriptors an MP4 file has around it.
static void add_aac_cookie(AzaBuf *cookie, AzaStr setup) {
  uint8_t size = (uint8_t)setup.length;
  uint8_t head[] = {3, (uint8_t)(size + 23), 0, 0, 0, 4, (uint8_t)(size + 15), 0x40, 0x15, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 5, size};
  aza_add(cookie, aza_bytes(head, sizeof head));
  aza_add(cookie, setup);
  aza_add(cookie, aza_bytes("\6\1\2", 3));
}

static bool describe(const Sound *sound, AudioStreamBasicDescription *in, AzaBuf *cookie) {
  *in = (AudioStreamBasicDescription){.mSampleRate = sound->rate, .mChannelsPerFrame = sound->channels};
  switch (sound->codec) {
    case CODEC_ALAC:
      in->mFormatID = kAudioFormatAppleLossless;
      in->mFormatFlags = sound->bits == 16 ? kAppleLosslessFormatFlag_16BitSourceData
                         : sound->bits == 20 ? kAppleLosslessFormatFlag_20BitSourceData
                         : sound->bits == 24 ? kAppleLosslessFormatFlag_24BitSourceData
                                             : kAppleLosslessFormatFlag_32BitSourceData;
      in->mFramesPerPacket = aza_be32(sound->setup.at);
      aza_add(cookie, sound->setup);
      return true;
    case CODEC_OPUS:
      in->mFormatID = kAudioFormatOpus;
      aza_add(cookie, sound->setup);
      return true;
    default: break;
  }
  if (sound->setup.length < 2 || sound->setup.length > 100) return false;
  in->mFormatID = kAudioFormatMPEG4AAC;
  in->mFramesPerPacket = 1024;
  add_aac_cookie(cookie, sound->setup);
  // Its own header knows better than the container what's in it.
  AudioStreamBasicDescription said = {.mFormatID = kAudioFormatMPEG4AAC};
  UInt32 size = sizeof said;
  if (AudioFormatGetProperty(kAudioFormatProperty_FormatInfo, (UInt32)cookie->length, cookie->at, &size, &said) == noErr && said.mSampleRate > 0 &&
      said.mChannelsPerFrame > 0) {
    *in = said;
  }
  return true;
}

Codec *codec_apple(const Sound *sound, AzaError *error) {
  AudioStreamBasicDescription in;
  AzaBuf cookie = {0};
  Apple *apple = AZA_NEW(Apple);
  apple->codec = (Codec){.decode = apple_decode, .reset = apple_reset, .close = apple_close};
  apple->kind = sound->codec;
  OSStatus status = describe(sound, &in, &cookie) && in.mChannelsPerFrame <= 32 ? noErr : kAudioConverterErr_FormatNotSupported;
  apple->codec.rate = (uint32_t)in.mSampleRate;
  apple->codec.channels = in.mChannelsPerFrame;
  if (status == noErr) {
    uint32_t frame = in.mChannelsPerFrame * (uint32_t)sizeof(float);
    AudioStreamBasicDescription out = {
        .mSampleRate = in.mSampleRate,
        .mFormatID = kAudioFormatLinearPCM,
        .mFormatFlags = kAudioFormatFlagsNativeFloatPacked,
        .mBytesPerPacket = frame,
        .mFramesPerPacket = 1,
        .mBytesPerFrame = frame,
        .mChannelsPerFrame = in.mChannelsPerFrame,
        .mBitsPerChannel = 32,
    };
    status = AudioConverterNew(&in, &out, &apple->converter);
  }
  if (status == noErr) status = AudioConverterSetProperty(apple->converter, kAudioConverterDecompressionMagicCookie, (UInt32)cookie.length, cookie.at);
  aza_free(&cookie);
  if (status != noErr) {
    aza_fail(error, AZA_FAILED, "the system can't play this kind of sound");
    if (error) error->status = status;
    apple_close(&apple->codec);
    return NULL;
  }
  apple->room = FRAMES_MOST;
  if (in.mFramesPerPacket >= apple->room) apple->room = in.mFramesPerPacket < 1 << 20 ? in.mFramesPerPacket + 1 : 1 << 20;
  apple->out = AZA_ARRAY(float, apple->room * apple->codec.channels);
  apple->sorted = AZA_ARRAY(float, apple->room * apple->codec.channels);
  return &apple->codec;
}
