#pragma once
#include "network_decoder.hpp"
#include "network_downloader.hpp"

// one progressive MP4 (audio + video muxed), software or MVD decoding
class StreamDecoder {
	NetworkDecoder decoder;
	NetworkDecoderFFmpegIOData io;
	NetworkStream *stream = NULL;
	bool inited = false;
	bool mvd_inited = false;

	bool init_mvd();
public:
	bool &hw_decoder_enabled = decoder.hw_decoder_enabled;
	volatile bool &interrupt = decoder.interrupt;
	volatile const bool &ready = decoder.ready;
	int last_http_status = 0; // of the stream that failed to open
	bool last_stream_error = false;

	using PacketType = NetworkDecoder::PacketType;
	using DecoderType = NetworkDecoder::DecoderType;
	using VideoFormatInfo = NetworkDecoder::VideoFormatInfo;
	using AudioFormatInfo = NetworkDecoder::AudioFormatInfo;

	// `stream` must already be registered with a downloader; it is released by deinit()
	Result_with_string init(NetworkStream *stream, bool request_hw_decoder);
	void deinit();

	void set_frame_cores_enabled(bool *enabled) { decoder.set_frame_cores_enabled(enabled); }
	void set_slice_cores_enabled(bool *enabled) { decoder.set_slice_cores_enabled(enabled); }
	void set_low_power(bool low_power) { decoder.low_power = low_power; }
	void set_frame_skip(bool skip) { decoder.set_frame_skip(skip); }

	VideoFormatInfo get_video_info() { return decoder.get_video_info(); }
	AudioFormatInfo get_audio_info() { return decoder.get_audio_info(); }
	double get_duration() { return inited ? io.get_duration() : 0; }
	DecoderType get_decoder_type() { return decoder.get_decoder_type(); }
	const char *get_network_waiting_status() { return decoder.get_network_waiting_status(); }
	int get_stream_http_status() { return stream ? stream->http_status : 0; }
	bool stream_failed() { return stream && stream->error; }
	double get_buffered_ratio() { return stream ? stream->get_download_percentage() / 100.0 : 0; }

	PacketType next_decode_type() { return decoder.next_decode_type(); }
	Result_with_string decode_video(int *width, int *height, bool *key_frame) { return decoder.decode_video(width, height, key_frame); }
	Result_with_string decode_audio(int *size, u8 **data, double *cur_pos) { return decoder.decode_audio(size, data, cur_pos); }
	Result_with_string get_decoded_video_frame(int width, int height, u8 **data, double *cur_pos) { return decoder.get_decoded_video_frame(width, height, data, cur_pos); }
	Result_with_string seek(s64 microseconds);
};
