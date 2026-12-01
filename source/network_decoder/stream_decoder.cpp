#include "headers.hpp"
#include "stream_decoder.hpp"

bool StreamDecoder::init_mvd() {
	if (mvd_inited) return true;
	Result mvd_result = -1;
	for (int mb = 15; mb >= 5; mb--) {
		mvd_result = mvdstdInit(MVDMODE_VIDEOPROCESSING, MVD_INPUT_H264, MVD_OUTPUT_BGR565, 1000000 * mb, NULL);
		if (mvd_result == 0) {
			logger.info("dec/init", "mvdstdInit ok at " + std::to_string(mb) + " MB");
			break;
		}
	}
	if (mvd_result != 0) logger.error("dec/init", "mvdstdInit failed", mvd_result);
	else mvd_inited = true;
	return mvd_inited;
}

Result_with_string StreamDecoder::init(NetworkStream *stream, bool request_hw_decoder) {
	Result_with_string result;
	if (inited) deinit();
	this->stream = stream;

	last_http_status = 0;
	last_stream_error = false;
	if (request_hw_decoder && !init_mvd()) request_hw_decoder = false;

	decoder.interrupt = false;
	result = io.init(stream, &decoder);
	if (result.code != 0) goto fail;
	decoder.change_ffmpeg_io_data(io, 0);
	result = decoder.init(request_hw_decoder);
	if (result.code != 0) goto fail;
	result = decoder.init_filter();
	if (result.code != 0) goto fail;
	inited = true;
	return result;

	fail :
	decoder.deinit();
	decoder.deinit_filter();
	io.deinit(false);
	if (mvd_inited) {
		mvdstdExit();
		mvd_inited = false;
	}
	last_http_status = stream->http_status;
	last_stream_error = stream->error;
	stream->quit_request = true;
	this->stream = NULL;
	return result;
}

void StreamDecoder::deinit() {
	if (!inited) return;
	inited = false;
	decoder.deinit();
	decoder.deinit_filter();
	io.deinit(false);
	if (stream) stream->quit_request = true;
	stream = NULL;
	if (mvd_inited) {
		mvdstdExit();
		mvd_inited = false;
	}
}

Result_with_string StreamDecoder::seek(s64 microseconds) {
	if (decoder.need_reinit) {
		decoder.need_reinit = false;
		Result_with_string result = io.reinit();
		if (result.code != 0) return result;
		decoder.change_ffmpeg_io_data(io, 0);
	}
	decoder.clear_buffer();
	decoder.deinit_filter();
	decoder.init_filter();
	// seeking right to the end makes ffmpeg read the whole file again
	double duration = get_duration();
	if (duration > 1) microseconds = std::max(0.0, std::min((double) microseconds, (duration - 0.5) * 1000000));
	else microseconds = 0;
	return decoder.seek(microseconds);
}
