#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>

/* Converts interleaved 16-bit samples; the caller frees *Out. Returns the frames written, or -1. */
int64_t plana_convert_pcm16(
    const int16_t* Samples, uint64_t Frames, uint32_t Channels, uint32_t SampleRate, uint32_t OutChannels,
    uint32_t OutSampleRate, float** Out
) {
    ma_data_converter_config Config =
        ma_data_converter_config_init(ma_format_s16, ma_format_f32, Channels, OutChannels, SampleRate, OutSampleRate);
    ma_data_converter Converter;
    memset(&Converter, 0, sizeof(Converter));
    if (ma_data_converter_init(&Config, NULL, &Converter) != MA_SUCCESS) {
        return -1;
    }
    ma_uint64 OutFrames = 0;
    ma_data_converter_get_expected_output_frame_count(&Converter, Frames, &OutFrames);
    OutFrames += 64;
    *Out = calloc((size_t)OutFrames * OutChannels, sizeof(float));
    ma_uint64 InFrames = Frames;
    ma_result Result = *Out == NULL
        ? MA_OUT_OF_MEMORY
        : ma_data_converter_process_pcm_frames(&Converter, Samples, &InFrames, *Out, &OutFrames);
    ma_data_converter_uninit(&Converter, NULL);
    return Result == MA_SUCCESS ? (int64_t)OutFrames : -1;
}

/* A decoder of WAV, FLAC or MP3 bytes, which must outlive it. OutChannels and OutSampleRate 0 keep the file's. */
ma_decoder* plana_open_decoder(const uint8_t* Bytes, size_t Size, uint32_t OutChannels, uint32_t OutSampleRate) {
    ma_decoder_config Config = ma_decoder_config_init(ma_format_f32, OutChannels, OutSampleRate);
    ma_decoder* Decoder = calloc(1, sizeof(ma_decoder));
    if (Decoder != NULL && ma_decoder_init_memory(Bytes, Size, &Config, Decoder) != MA_SUCCESS) {
        free(Decoder);
        return NULL;
    }
    return Decoder;
}

uint32_t plana_decoder_channels(const ma_decoder* Decoder) {
    return Decoder->outputChannels;
}

/* Returns the frames read; 0 at the end. *Failed tells whether nothing more can follow. */
uint64_t plana_read_decoder(ma_decoder* Decoder, float* Out, uint64_t Frames, int32_t* Ended) {
    ma_uint64 Read = 0;
    *Ended = ma_decoder_read_pcm_frames(Decoder, Out, Frames, &Read) != MA_SUCCESS;
    return Read;
}

void plana_close_decoder(ma_decoder* Decoder) {
    ma_decoder_uninit(Decoder);
    free(Decoder);
}
